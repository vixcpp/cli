#include "NativePackageSourceProjection.hpp"
#include "NativePackageCmake.hpp"
#include "NativeWorkspaceCmake.hpp"
#include <algorithm>
#include <iostream>
#include <set>
#include <stdexcept>
#include <vector>
#include <vix/cli/project/native/ProjectLockState.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/project/native/Validation.hpp>
#include <vix/json/json.hpp>

namespace p = vix::cli::project::native;
namespace n = vix::engine::native;
namespace fs = std::filesystem;
namespace
{
  std::string text(const fs::path &path)
  {
    const auto bytes = path.generic_u8string();
    return {bytes.begin(), bytes.end()};
  }
  fs::path path(std::string_view bytes) { return fs::path{std::u8string{bytes.begin(), bytes.end()}}; }
  std::string version_text(const p::Version &version)
  {
    auto result =
        std::to_string(version.major) + "." + std::to_string(version.minor) + "." + std::to_string(version.patch);
    if (version.prerelease)
      result += "-" + *version.prerelease;
    return result;
  }
  std::pair<std::string, std::string> binding(std::string_view value, char separator)
  {
    const auto split = value.find(separator);
    if (split == value.npos || split == 0 || split + 1 == value.size() ||
        value.find(separator, split + 1) != value.npos)
      throw std::runtime_error("invalid source package binding");
    return {std::string{value.substr(0, split)}, std::string{value.substr(split + 1)}};
  }
} // namespace
static int source_main(int argc, char **argv)
try
{
  if (argc >= 2 && std::string_view{argv[1]} == "--cmake-workspace") return native_workspace_cmake(argc, argv);
  if (argc == 2 && std::string_view{argv[1]} == "--help")
  {
    std::cout << "Usage: vix-package-source WORKSPACE CONTRACT --export SOURCE=TARGET "
                 "[--external SOURCE=ALIAS/EXPORT ...] "
                 "[--cmake-export TARGET=ALIAS ...] [--cmake-import ALIAS/EXPORT=TARGET ...]\n"
                 "Prepare source-package metadata with the existing Engine graph and manifest contracts.\n"
                 "JSON output is preparation metadata; absolute source locators must not enter published content.\n";
    std::cout << "External compatibility only: --cmake-workspace WORKSPACE --name NAME --version VERSION "
                 "--export SOURCE=TARGET --cmake-export TARGET=ALIAS [--cmake-boundary SOURCE=ALIAS] "
                 "[--cmake-optional-boundary SOURCE=ALIAS]\n";
    return 0;
  }
  if (argc < 5 || argc > 2054 || (argc - 3) % 2 != 0)
    throw std::runtime_error("expected workspace, package contract and explicit source target bindings; use --help");
  const auto parsed = p::parse_package_contract_file(path(argv[2]));
  if (!parsed.valid())
    throw std::runtime_error("source package contract cannot be parsed");
  auto contract = *parsed.value;
  const auto *identity = std::get_if<p::RegistryPackageContractIdentity>(&contract.identity);
  if (!identity || !std::holds_alternative<p::NativeVixIntegration>(contract.integration))
    throw std::runtime_error("source preparation requires a native Registry package contract");
  const auto contractValidation = p::validate_package_contract(contract);
  if (!contractValidation.valid())
    throw std::runtime_error(contractValidation.issues.front().message);
  p::detail::NativePackageSourceRequest request;
  std::map<std::string, std::string> cmakeExports, cmakeImports;
  request.name = identity->identity.publisher + "-" + identity->identity.name;
  for (int index = 3; index < argc; index += 2)
  {
    const auto [source, destination] = binding(argv[index + 1], '=');
    if (std::string_view{argv[index]} == "--export")
    {
      if (!request.targets.emplace(source, destination).second)
        throw std::runtime_error("duplicate source export binding");
    }
    else if (std::string_view{argv[index]} == "--external")
    {
      const auto [alias, exported] = binding(destination, '/');
      const auto requirement = std::find_if(contract.packages.begin(), contract.packages.end(),
                                            [&](const auto &value) { return value.alias == alias; });
      if (requirement == contract.packages.end())
        throw std::runtime_error("external source binding has no declared package requirement");
      if (!request.externalTargets.emplace(source, p::detail::NativePackageExternalSource{*requirement, exported})
               .second)
        throw std::runtime_error("duplicate external source binding");
    }
    else if (std::string_view{argv[index]} == "--cmake-export")
    {
      if (!cmakeExports.emplace(source, destination).second)
        throw std::runtime_error("duplicate CMake export binding");
    }
    else if (std::string_view{argv[index]} == "--cmake-import")
    {
      if (!cmakeImports.emplace(source, destination).second)
        throw std::runtime_error("duplicate CMake import binding");
    }
    else
      throw std::runtime_error("unknown source package preparation argument");
  }
  std::set<std::string> declared, selected;
  for (const auto &exported : contract.exports)
  {
    const auto *native = std::get_if<p::NativeExportMapping>(&exported.mapping);
    if (!native)
      throw std::runtime_error("native package export mapping is required");
    declared.insert(native->projectTarget);
  }
  for (const auto &[source, destination] : request.targets)
  {
    (void)source;
    selected.insert(destination);
  }
  if (declared != selected)
    throw std::runtime_error("source target selection differs from package export mappings");
  const auto loaded = n::load_native_workspace(path(argv[1]), nullptr, nullptr,
                                               n::ConditionalInputAvailability::deferred_to_native_plan);
  if (!loaded.valid())
    throw std::runtime_error(loaded.issues.empty() ? "cannot load source workspace" : loaded.issues.front().message);
  const auto &workspace = *loaded.value;
  const auto projection = p::detail::project_native_package_sources(workspace, request);
  if (!projection.valid())
    throw std::runtime_error(projection.issues.front());
  if (p::project_requirements_digest(projection.project) !=
      p::project_requirements_digest(p::NativeProject{2, request.name, {}, {}, {}, contract.packages}))
    throw std::runtime_error("source package graph does not consume exactly its declared dependency requirements");
  std::set<std::string> includes;
  nlohmann::json sources = nlohmann::json::array(), includeDirectories = nlohmann::json::array();
  for (const auto &target : projection.project.targets)
  {
    for (const auto &source : target.sources)
      sources.push_back(source);
    for (const auto &group : target.sourceGroups)
      for (const auto &source : group.sources)
        sources.push_back(source);
    const auto retain = [&](const auto &groups)
    {
      for (const auto &group : groups)
        for (const auto &directory : group.paths)
        {
          includeDirectories.push_back(directory);
          if (group.visibility != n::UsageVisibility::private_)
            includes.insert(directory);
        }
    };
    retain(target.includes);
    for (const auto &variant : target.platformRequirements)
      retain(variant.includes);
  }
  auto &integration = std::get<p::NativeVixIntegration>(contract.integration);
  integration.includeRoots.clear();
  for (const auto &directory : includes)
    if (std::none_of(includes.begin(), includes.end(),
                     [&](const auto &other) { return directory != other && directory.starts_with(other + '/'); }))
      integration.includeRoots.push_back(directory);
  const auto exports = p::validate_native_export_mappings(projection.project, contract);
  if (!exports.valid())
    throw std::runtime_error(exports.issues.front().message);
  const auto serialized = p::serialize_package_contract_text(contract);
  if (!serialized.valid())
    throw std::runtime_error("projected source package contract serialization failed");
  nlohmann::json owners = nlohmann::json::array();
  for (const auto &[root, destination] : projection.owners)
  {
    const auto owner = std::find_if(workspace.projects.begin(), workspace.projects.end(),
                                    [&](const auto &value) { return value.root == root; });
    if (owner == workspace.projects.end())
      throw std::runtime_error("projected source owner is not in its workspace");
    owners.push_back({{"member", owner->member},
                      {"root", text(root)},
                      {"destination", text(destination)},
                      {"manifest_sha256", owner->manifestIdentity}});
  }
  const auto root = std::find_if(workspace.projects.begin(), workspace.projects.end(),
                                 [](const auto &value) { return value.member == "."; });
  if (root == workspace.projects.end())
    throw std::runtime_error("source workspace root unavailable");
  nlohmann::json dependencies = nlohmann::json::object();
  for (const auto &requirement : contract.packages)
    if (const auto *registry = std::get_if<p::RegistryRequirement>(&requirement.source))
    {
      dependencies[requirement.alias] =
          std::visit([](const auto &value) { return nlohmann::json{{"version", version_text(value.version)}}; },
                     registry->version);
      dependencies[requirement.alias]["exact"] = std::holds_alternative<p::ExactVersion>(registry->version);
    }
  nlohmann::json metadata{{"format", 1},
                              {"package",
                               {{"registry", identity->identity.registry},
                                {"publisher", identity->identity.publisher},
                                {"name", identity->identity.name},
                                {"version", version_text(identity->version)}}},
                              {"dependencies", std::move(dependencies)},
                              {"manifest", projection.manifest},
                              {"contract", *serialized.text},
                              {"owners", std::move(owners)},
                              {"sources", std::move(sources)},
                              {"include_directories", std::move(includeDirectories)},
                              {"workspace_manifest_sha256", root->manifestIdentity}};
  if (!cmakeExports.empty())
  {
    std::set<std::string> exported;
    for (const auto &[name, alias] : cmakeExports) { (void)alias; exported.insert(name); }
    if (exported != selected)
      throw std::runtime_error("CMake export bindings must match the declared public native exports");
    const auto compatibility = p::detail::project_native_package_cmake(projection.project, cmakeExports, cmakeImports);
    metadata["cmake"] = {{"targets", compatibility.targets}, {"requirements", compatibility.requirements},
                          {"installed_aliases", compatibility.installedAliases}, {"languages", compatibility.languages}};
  }
  else if (!cmakeImports.empty()) throw std::runtime_error("CMake imports require explicit source export bindings");
  std::cout << metadata.dump(2) << '\n';
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << "vix-package-source: " << error.what() << '\n';
  return 1;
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
    for (auto &argument : owned)
      arguments.push_back(argument.data());
    arguments.push_back(nullptr);
    return source_main(argc, arguments.data());
  }
  catch (const std::exception &error)
  {
    std::cerr << "vix-package-source: " << error.what() << '\n';
    return 1;
  }
}
#else
int main(int argc, char **argv) { return source_main(argc, argv); }
#endif
