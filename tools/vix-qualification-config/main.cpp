// Maintainer-only feature projection for isolated qualification workspaces.
// Parsing, validation and serialization remain owned by the existing models.
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <iostream>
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
                   "--ipo=on|off explicitly selects IPO for that qualification copy.\n";
      return 0;
    }
    if (argc < 3 || argc > 261)
      throw std::runtime_error("provide a workspace and at most 256 explicit feature selections");
    bool allDocuments = false;
    std::string testPolicy{"all"};
    std::optional<bool> ipo;
    bool testPolicySeen = false;
    std::vector<std::string_view> selections;
    for (int index = 2; index < argc; ++index)
    {
      const std::string_view argument{argv[index]};
      if (argument == "--documents")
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
    if (selections.size() > 256 || (!allDocuments && selections.empty()))
      throw std::runtime_error("provide between 1 and 256 explicit feature selections or --documents");
    if (!allDocuments && (testPolicySeen || ipo))
      throw std::runtime_error("test and IPO policies require --documents");
    const std::string_view rootText{argv[1]};
    if (rootText.empty() || rootText.size() > 65536)
      throw std::runtime_error("invalid qualification workspace path");
    const auto root = fs::path{std::u8string{rootText.begin(), rootText.end()}};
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
      for (const auto &document : *documents.value)
      {
        frontend::NativeProject value{document.member == "." ? project : document.project};
        if (testPolicy != "all")
          std::erase_if(value.tests, [&](const auto &test) {
            const bool command = !test.command.empty() || !test.runner.empty();
            return testPolicy == "commands" ? !command : command;
          });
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
