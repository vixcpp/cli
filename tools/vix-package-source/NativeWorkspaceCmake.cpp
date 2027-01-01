#include "NativeWorkspaceCmake.hpp"
#include "NativePackageCmake.hpp"
#include "NativePackageSourceProjection.hpp"
#include <vix/cli/project/native/Validation.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <iostream>
#include <map>
#include <string>
#include <set>
#include <stdexcept>
#include <string_view>

namespace
{
  namespace p = vix::cli::project::native;
  namespace n = vix::engine::native;
  namespace fs = std::filesystem;
  std::string text(const fs::path &path)
  {
    const auto bytes = path.generic_u8string();
    return {bytes.begin(), bytes.end()};
  }
  bool identifier(std::string_view value)
  {
    return !value.empty() && value.size() <= 256 &&
        std::all_of(value.begin(), value.end(), [](unsigned char c) {
          return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        });
  }
}

int native_workspace_cmake(int argc, char **argv)
{
  if (argc < 11 || argc > 2056 || (argc - 3) % 2 != 0)
    throw std::runtime_error("external CMake preparation requires WORKSPACE and explicit name/version/export bindings");
  p::detail::NativePackageSourceRequest request;
  request.compatibilityOnly = true;
  std::string version;
  std::map<std::string, std::string> aliases;
  for (int index = 3; index < argc; index += 2)
  {
    const std::string_view option{argv[index]}, argument{argv[index + 1]};
    if (argument.empty() || argument.size() > 65536)
      throw std::runtime_error("external CMake preparation value is empty or excessive");
    if (option == "--name")
    {
      if (!request.name.empty() || !identifier(argument)) throw std::runtime_error("invalid or duplicate external CMake name");
      request.name = argument;
      continue;
    }
    if (option == "--version")
    {
      if (!version.empty() || !identifier(argument) || !p::parse_version_requirement_constraint("exact=" + std::string{argument}).valid() ||
          std::count(argument.begin(), argument.end(), '.') != 2 || argument.find_first_not_of("0123456789.") != argument.npos)
        throw std::runtime_error("external CMake version requires an explicit numeric semantic version");
      version = argument;
      continue;
    }
    const auto split = argument.find('=');
    if (split == 0 || split == argument.npos || split + 1 == argument.size() || argument.find('=', split + 1) != argument.npos)
      throw std::runtime_error("external CMake binding requires NAME=VALUE");
    const std::string key{argument.substr(0, split)}, value{argument.substr(split + 1)};
    const bool optional = option == "--cmake-optional-boundary";
    auto *destination = option == "--export" ? &request.targets : option == "--cmake-export" ? &aliases :
        (option == "--cmake-boundary" || optional) ? &request.externalCmakeTargets : nullptr;
    if (!destination || !destination->emplace(key, value).second)
      throw std::runtime_error("unknown or duplicate external CMake binding");
    if (optional) request.optionalExternalCmakeTargets.insert(key);
  }
  if (request.name.empty() || version.empty() || aliases.size() != request.targets.size())
    throw std::runtime_error("external CMake preparation requires matching name/version/native exports and public aliases");
  for (const auto &[source, target] : request.targets)
  {
    (void)source;
    if (!aliases.contains(target)) throw std::runtime_error("external CMake alias does not match its native export");
  }
  const auto root = fs::path{std::u8string{argv[2], argv[2] + std::char_traits<char>::length(argv[2])}};
  const auto loaded = n::load_native_workspace(root, nullptr, nullptr, n::ConditionalInputAvailability::deferred_to_native_plan);
  if (!loaded.valid()) throw std::runtime_error(loaded.issues.empty() ? "invalid external source workspace" : loaded.issues.front().message);
  const auto projection = p::detail::project_native_package_sources(*loaded.value, request);
  if (!projection.valid() || !projection.compatibilityOnly || !projection.manifest.empty())
    throw std::runtime_error(projection.issues.empty() ? "invalid external CMake source projection" : projection.issues.front());
  auto cmake = p::detail::project_native_package_cmake(projection.project, aliases, {}, projection.externalCmakeTargets);
  nlohmann::json sources = nlohmann::json::array(), includes = nlohmann::json::array(), owners = nlohmann::json::array();
  for (const auto &target : projection.project.targets)
  {
    for (const auto &source : target.sources) sources.push_back(source);
    for (const auto &group : target.sourceGroups) for (const auto &source : group.sources) sources.push_back(source);
    for (const auto &group : target.includes) for (const auto &include : group.paths)
      includes.push_back({{"path", include}, {"public", group.visibility != n::UsageVisibility::private_}});
    for (const auto &variant : target.platformRequirements)
      for (const auto &group : variant.includes) for (const auto &include : group.paths)
        includes.push_back({{"path", include}, {"public", group.visibility != n::UsageVisibility::private_}});
  }
  for (const auto &[owner, destination] : projection.owners)
  {
    const auto document = std::find_if(loaded.value->projects.begin(), loaded.value->projects.end(),
        [&](const auto &entry) { return entry.root == owner; });
    if (document == loaded.value->projects.end()) throw std::runtime_error("external source owner is not in its workspace");
    owners.push_back({{"member", document->member}, {"root", text(owner)}, {"destination", text(destination)},
                      {"manifest_sha256", document->manifestIdentity}});
  }
  const auto output = nlohmann::json{{"format", 1}, {"purpose", "external-cmake"}, {"name", request.name}, {"version", version},
      {"owners", std::move(owners)}, {"sources", std::move(sources)}, {"include_directories", std::move(includes)},
      {"external_targets", projection.externalCmakeTargets},
      {"cmake", {{"targets", cmake.targets}, {"requirements", cmake.requirements},
                  {"installed_aliases", cmake.installedAliases}, {"languages", cmake.languages}}}}.dump();
  if (output.size() > 128u * 1024u * 1024u) throw std::runtime_error("external CMake source metadata exceeds its byte budget");
  std::cout << output << '\n';
  if (!std::cout) throw std::runtime_error("cannot publish external CMake source metadata");
  return 0;
}
