// Maintainer-only feature projection for isolated qualification workspaces.
// Parsing, validation and serialization remain owned by the existing models.
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeTestInvocation.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace native = vix::engine::native;
namespace frontend = vix::cli::project::native;
namespace fs = std::filesystem;

namespace
{
  std::vector<std::string> feature_names(std::string_view text)
  {
    std::vector<std::string> result;
    while (!text.empty())
    {
      const auto comma = text.find(',');
      const auto name = text.substr(0, comma);
      if (name.empty()) throw std::runtime_error("feature selections cannot contain empty names");
      result.emplace_back(name);
      if (comma == text.npos) break;
      text.remove_prefix(comma + 1);
      if (text.empty()) throw std::runtime_error("feature selections cannot end with a comma");
    }
    return result;
  }

  std::string public_input_hex(std::string_view locator)
  {
    if (locator.empty() || locator.size() > 65536 || locator.find('\0') != locator.npos)
      throw std::runtime_error("invalid explicit installer public-input locator");
    std::ifstream input(fs::path{std::u8string{locator.begin(), locator.end()}}, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read explicit installer public input");
    std::string result;
    constexpr char hex[]{"0123456789abcdef"};
    for (char byte; input.get(byte);)
    {
      if (result.size() >= 131072) throw std::runtime_error("installer public input exceeds 64 KiB");
      const auto value = static_cast<unsigned char>(byte);
      result.push_back(hex[value >> 4]); result.push_back(hex[value & 15]);
    }
    if (!input.eof() || input.bad() || result.empty()) throw std::runtime_error("installer public input is empty or incomplete");
    return result;
  }

  int run(int argc, char **argv)
  {
    if (argc == 2 && std::string_view{argv[1]} == "--help")
    {
      std::cout << "Usage: vix-qualification-config WORKSPACE MEMBER=FEATURE[,FEATURE...]...\n"
                   "Print a validated native manifest for an isolated qualification copy.\n"
                   "Selections replace that member's features; MEMBER= disables them.\n"
                   "Use .=FEATURE for root features. No input files are modified.\n"
                   "--documents emits all validated manifests as JSON for an isolated copy.\n"
                   "--tests=all|compiled|commands partitions execution without changing registrations.\n"
                   "--ipo=on|off explicitly selects IPO for that qualification copy.\n"
                   "--test-inventory=FILTER --platform=TRIPLE projects Engine's eligible test identities.\n"
                   "--target-inventory=FILTER --platform=TRIPLE projects configured native target identities.\n"
                   "--test-prefix=JSON supplies a literal host runner for compiled run tests only.\n"
                   "--test-timeouts=JSON supplies explicit bounded qualification deadlines by qualified test name.\n"
                   "--release-version=VERSION selects the candidate's native configured version header.\n"
                   "--installer-trust=FILE --installer-source=FILE embed explicit public provisioning inputs.\n";
      return 0;
    }
    if (argc < 3 || argc > 261)
      throw std::runtime_error("provide a workspace and at most 256 explicit feature selections");
    bool allDocuments = false;
    std::string testPolicy{"all"};
    std::optional<bool> ipo;
    std::optional<std::string> testInventory;
    std::optional<std::string> targetInventory;
    std::optional<std::string> testPrefix;
    std::optional<std::string> testTimeouts;
    std::optional<std::string> inventoryPlatform;
    std::optional<std::string> releaseVersion, installerTrust, installerSource;
    bool testPolicySeen = false;
    std::vector<std::string_view> selections;
    for (int index = 2; index < argc; ++index)
    {
      const std::string_view argument{argv[index]};
      const auto explicitValue = [&](std::string_view prefix, std::optional<std::string> &destination) {
        if (destination || argument.size() <= prefix.size() || argument.size() > 65536)
          throw std::runtime_error("duplicate, empty or excessive explicit release projection input");
        destination = argument.substr(prefix.size());
      };
      if (argument.starts_with("--release-version=")) explicitValue("--release-version=", releaseVersion);
      else if (argument.starts_with("--target-inventory=")) explicitValue("--target-inventory=", targetInventory);
      else if (argument.starts_with("--test-prefix=")) explicitValue("--test-prefix=", testPrefix);
      else if (argument.starts_with("--test-timeouts=")) explicitValue("--test-timeouts=", testTimeouts);
      else if (argument.starts_with("--installer-trust=")) explicitValue("--installer-trust=", installerTrust);
      else if (argument.starts_with("--installer-source=")) explicitValue("--installer-source=", installerSource);
      else if (argument.starts_with("--test-inventory="))
      {
        if (testInventory || argument.size() > 65536) throw std::runtime_error("duplicate or excessive test inventory filter");
        testInventory = argument.substr(17);
      }
      else if (argument.starts_with("--platform="))
      {
        if (inventoryPlatform || argument.size() > 4096) throw std::runtime_error("duplicate or excessive inventory platform");
        inventoryPlatform = argument.substr(11);
      }
      else if (argument == "--documents")
      {
        if (allDocuments) throw std::runtime_error("duplicate --documents selection");
        allDocuments = true;
      }
      else if (argument.starts_with("--tests="))
      {
        if (testPolicySeen) throw std::runtime_error("duplicate test policy");
        testPolicySeen = true;
        testPolicy = argument.substr(8);
        if (testPolicy != "all" && testPolicy != "compiled" && testPolicy != "commands")
          throw std::runtime_error("test policy must be all, compiled or commands");
      }
      else if (argument.starts_with("--ipo="))
      {
        if (ipo) throw std::runtime_error("duplicate IPO selection");
        const auto value = argument.substr(6);
        if (value != "on" && value != "off") throw std::runtime_error("IPO selection must be on or off");
        ipo = value == "on";
      }
      else selections.push_back(argument);
    }
    const std::string_view rootText{argv[1]};
    if (rootText.empty() || rootText.size() > 65536)
      throw std::runtime_error("invalid qualification workspace path");
    const auto root = fs::path{std::u8string{rootText.begin(), rootText.end()}};
    if (testInventory || targetInventory)
    {
      if ((testInventory && targetInventory) || !inventoryPlatform || allDocuments || ipo || testPolicySeen || !selections.empty() || releaseVersion || installerTrust || installerSource || testPrefix || testTimeouts)
        throw std::runtime_error("test inventory requires only an explicit --platform and literal filter");
      const auto platform = native::native_source_platform_from_compiler_target(*inventoryPlatform);
      if (!platform.operatingSystem || !platform.architecture)
        throw std::runtime_error("test inventory requires a known target platform and architecture");
      const auto workspace = native::load_native_workspace(root, nullptr, &platform,
          native::ConditionalInputAvailability::deferred_to_native_plan);
      if (!workspace.valid()) throw std::runtime_error(workspace.issues.empty() ? "invalid native workspace" : workspace.issues.front().message);
      nlohmann::json tests = nlohmann::json::array();
      for (const auto &project : workspace.value->projects)
      {
        if (targetInventory)
        {
          for (const auto &target : project.project.targets)
          {
            const auto name = native::workspace_qualified_name(project.member, target.name);
            if (name.find(*targetInventory) == name.npos) continue;
            const auto kind = native::native_target_is_imported(target) ? "imported" :
                target.kind == native::TargetKind::interface_library ? "interface" :
                target.kind == native::TargetKind::static_library ? "static" :
                target.kind == native::TargetKind::shared_library ? "shared" : "executable";
            const bool test = std::any_of(project.project.tests.begin(), project.project.tests.end(),
                [&](const auto &entry) { return entry.target == target.name; });
            tests.push_back({{"name", name}, {"kind", kind}, {"test", test}, {"sources", target.sources},
                             {"features", project.project.enabledFeatures}});
          }
          continue;
        }
        std::vector<const native::TestRegistration *> registrations;
        for (const auto &test : project.project.tests) registrations.push_back(&test);
        const auto eligible = native::select_native_tests(registrations, platform);
        if (!eligible.valid()) throw std::runtime_error(eligible.issue);
        for (const auto index : eligible.selected)
        {
          const auto &test = *registrations[index];
          const auto name = native::workspace_qualified_name(project.member, test.name);
          if (name.find(*testInventory) == name.npos) continue;
          const auto target = test.target.empty() ? std::string{} : native::workspace_qualified_name(project.member, test.target);
          tests.push_back({{"name", name}, {"target", target}, {"kind", test.kind == native::NativeTestKind::compile_fail ?
              "compile-fail" : test.kind == native::NativeTestKind::compile_pass ? "compile-pass" : "run"}});
        }
      }
      const auto output = nlohmann::json{{"format", 1}, {targetInventory ? "targets" : "tests", std::move(tests)}}.dump();
      if (output.size() > 128u * 1024u * 1024u) throw std::runtime_error("test inventory exceeds its metadata budget");
      std::cout << output << '\n';
      if (!std::cout) throw std::runtime_error("unable to write native test inventory");
      return 0;
    }
    if (inventoryPlatform) throw std::runtime_error("inventory platform requires an explicit inventory");
    std::vector<std::string> prefix;
    std::map<std::string, int> timeouts;
    std::set<std::string> appliedTimeouts;
    if (testTimeouts)
    {
      if (!allDocuments) throw std::runtime_error("test timeouts require --documents");
      const auto parsed = nlohmann::json::parse(*testTimeouts);
      if (!parsed.is_object() || parsed.empty() || parsed.size() > 4096)
        throw std::runtime_error("test timeouts require a nonempty bounded JSON object");
      for (const auto &[name, milliseconds] : parsed.items())
      {
        if (name.empty() || name.size() > 4096 || name.find('\0') != name.npos ||
            !milliseconds.is_number_integer() || milliseconds < 1 || milliseconds > 600000)
          throw std::runtime_error("qualification test deadlines must be integer milliseconds from 1 through 600000");
        timeouts.emplace(name, milliseconds.get<int>());
      }
    }
    if (testPrefix)
    {
      if (!allDocuments) throw std::runtime_error("test prefix requires --documents");
      const auto parsed = nlohmann::json::parse(*testPrefix);
      if (!parsed.is_array() || parsed.empty() || parsed.size() > 64)
        throw std::runtime_error("test prefix requires a nonempty bounded JSON argv array");
      for (const auto &entry : parsed)
      {
        if (!entry.is_string()) throw std::runtime_error("test prefix arguments must be strings");
        auto value = entry.get<std::string>();
        if (value.empty() || value.find('\0') != value.npos)
          throw std::runtime_error("test prefix arguments must be nonempty and NUL-free");
        prefix.push_back(std::move(value));
      }
    }
    if ((releaseVersion || installerTrust || installerSource) && !allDocuments)
      throw std::runtime_error("release projection requires --documents");
    if (installerTrust.has_value() != installerSource.has_value())
      throw std::runtime_error("installer projection requires both explicit public inputs");
    if (releaseVersion && !frontend::parse_version_requirement_constraint("exact=" + *releaseVersion).valid())
      throw std::runtime_error("release projection requires an exact semantic version");
    const auto trustHex = installerTrust ? public_input_hex(*installerTrust) : std::string{};
    const auto sourceHex = installerSource ? public_input_hex(*installerSource) : std::string{};
    if (selections.size() > 256 || (!allDocuments && selections.empty()))
      throw std::runtime_error("provide between 1 and 256 explicit feature selections or --documents");
    if (!allDocuments && (testPolicySeen || ipo))
      throw std::runtime_error("test and IPO policies require --documents");
    const auto documents = native::read_native_project_documents(root);
    if (!documents.valid())
      throw std::runtime_error(documents.issues.empty() ? "unable to read native workspace" :
          documents.issues.front().fieldPath + ": " + documents.issues.front().message);
    frontend::NativeProject project{documents.value->front().project};
    std::set<std::string> selected;
    for (const auto binding : selections)
    {
      const auto equals = binding.find('=');
      if (binding.size() > 65536 || equals == 0 || equals == binding.npos || binding.find('=', equals + 1) != binding.npos)
        throw std::runtime_error("feature selection must be MEMBER=FEATURE[,FEATURE...]");
      const std::string member{binding.substr(0, equals)};
      if (!selected.insert(member).second)
        throw std::runtime_error("duplicate qualification member: " + member);
      const auto document = std::find_if(documents.value->begin(), documents.value->end(),
          [&](const auto &entry) { return entry.member == member; });
      if (document == documents.value->end())
        throw std::runtime_error("unknown qualification member: " + member);
      auto candidate = document->project;
      if (candidate.format != 2)
        throw std::runtime_error(member + ": qualification feature overrides require native manifest format 2");
      candidate.enabledFeatures = feature_names(binding.substr(equals + 1));
      const auto configured = native::configure_native_features(candidate);
      if (!configured.valid())
        throw std::runtime_error(member + ": " + (configured.validation.issues.empty() ?
            "invalid native feature selection" : configured.validation.issues.front().message));
      if (member == ".") project.enabledFeatures = std::move(candidate.enabledFeatures);
      else
      {
        const auto declaration = std::find_if(project.members.begin(), project.members.end(),
            [&](const auto &entry) { return entry.name == member; });
        if (declaration == project.members.end())
          throw std::runtime_error("member has no root workspace declaration: " + member);
        declaration->features = std::move(candidate.enabledFeatures);
      }
    }
    const auto serialize = [](const frontend::NativeProject &value) {
      const auto serialized = frontend::serialize_native_manifest(value);
      if (!serialized.valid())
        throw std::runtime_error(serialized.issues.empty() ? "native manifest serialization failed" :
            serialized.issues.front().message);
      return *serialized.text;
    };
    if (allDocuments)
    {
      nlohmann::json output{{"format", 1}, {"documents", nlohmann::json::array()}};
      std::size_t bytes = 0;
      bool versionApplied = false, installerApplied = false;
      for (const auto &document : *documents.value)
      {
        frontend::NativeProject value{document.member == "." ? project : document.project};
        if (value.name == "vix-cli")
        {
          for (auto &target : value.targets)
          {
            if (target.name == "cli" && releaseVersion)
            {
              for (auto &header : target.configuredHeaders)
                if (header.output == "vix_cli_version.hpp")
                {
                  header.values = {{"VIX_CLI_VERSION", *releaseVersion}};
                  versionApplied = true;
                }
            }
            if (target.name == "installer" && installerTrust)
              for (auto &header : target.configuredHeaders)
                if (header.output == "vix_installer_provisioned.hpp")
                {
                  header.values = {{"VIX_INSTALLER_TRUST_HEX", trustHex}, {"VIX_INSTALLER_SOURCE_HEX", sourceHex}};
                  installerApplied = true;
                }
          }
        }
        if (testPolicy != "all")
          std::erase_if(value.tests, [&](const auto &test) {
            const bool command = !test.command.empty() || !test.runner.empty();
            return testPolicy == "commands" ? !command : command;
          });
        for (auto &test : value.tests)
        {
          const auto name = native::workspace_qualified_name(document.member, test.name);
          if (const auto found = timeouts.find(name); found != timeouts.end())
          {
            test.timeout = std::chrono::milliseconds{found->second};
            appliedTimeouts.insert(name);
          }
        }
        if (testPrefix) for (auto &test : value.tests)
        {
          if (test.kind != native::NativeTestKind::run || test.target.empty()) continue;
          if (!test.runner.empty() && test.runner != prefix) throw std::runtime_error("test prefix cannot replace a declared target runner");
          test.runner = prefix;
        }
        if (ipo) for (auto &target : value.targets)
        {
          if (target.kind == native::TargetKind::interface_library || native::native_target_is_imported(target)) continue;
          target.interproceduralOptimization = ipo;
          target.interproceduralOptimizationProfiles = {};
        }
        auto text = serialize(value);
        constexpr std::size_t limit = 64u * 1024u * 1024u;
        if (text.size() > limit - bytes) throw std::runtime_error("qualification documents exceed their 64 MiB budget");
        bytes += text.size();
        const auto relative = document.member == "." ? std::filesystem::path{"vix.toml"} :
            document.declaredRoot.lexically_relative(documents.value->front().declaredRoot) / "vix.toml";
        if (relative.empty() || relative.is_absolute() || std::any_of(relative.begin(), relative.end(),
              [](const auto &part) { return part == ".."; }))
          throw std::runtime_error("qualification document escapes its workspace");
        const auto path = relative.generic_u8string();
        output["documents"].push_back({{"path", std::string{path.begin(), path.end()}}, {"manifest", std::move(text)}});
      }
      if ((releaseVersion && !versionApplied) || (installerTrust && !installerApplied))
        throw std::runtime_error("release projection requires the canonical CLI/installer targets");
      if (appliedTimeouts.size() != timeouts.size())
        throw std::runtime_error("qualification test deadline names an unavailable registration");
      const auto text = output.dump();
      if (text.size() > 128u * 1024u * 1024u) throw std::runtime_error("encoded qualification documents exceed their byte budget");
      std::cout << text << '\n';
    }
    else std::cout << serialize(project);
    if (!std::cout) throw std::runtime_error("unable to write qualification manifest");
    return 0;
  }

  int invoke(int argc, char **argv)
  {
    try { return run(argc, argv); }
    catch (const std::exception &error)
    {
      std::cerr << "vix-qualification-config: " << error.what() << '\n';
      return 1;
    }
  }
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
{
  try
  {
    std::vector<std::string> owned;
    for (int index = 0; index < argc; ++index)
    {
      const auto bytes = fs::path{argv[index]}.u8string();
      owned.emplace_back(bytes.begin(), bytes.end());
    }
    std::vector<char *> arguments;
    for (auto &argument : owned) arguments.push_back(argument.data());
    arguments.push_back(nullptr);
    return invoke(argc, arguments.data());
  }
  catch (const std::exception &error)
  {
    std::cerr << "vix-qualification-config: " << error.what() << '\n';
    return 1;
  }
}
#else
int main(int argc, char **argv) { return invoke(argc, argv); }
#endif
