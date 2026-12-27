#include "ExternalConfigurePreset.hpp"

#include <vix/cli/util/Hash.hpp>
#include <vix/env/Env.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <vector>

namespace vix::cli::project::cmake
{
  namespace
  {
    namespace fs = std::filesystem;
    using Json = nlohmann::json;

    struct Catalog
    {
      fs::path root;
      std::map<std::string, Json> presets;
      std::map<std::string, fs::path> presetDirectories;
      std::set<fs::path> visited;
      std::string identity;
      std::string error;
    };

    std::string environment_value(std::string_view name)
    {
      if (!vix::env::has(name)) return "<absent>";
      const auto value = vix::env::get(name);
      return value ? value.value() : "<unreadable>";
    }

    void append_field(std::string &identity, std::string_view value)
    {
      identity += std::to_string(value.size());
      identity += ':';
      identity += value;
    }

    std::optional<std::string> expand_path_macros(
        std::string value, const fs::path &root, const fs::path &fileDir,
        std::string_view presetName = {}, std::string_view generator = {},
        const Json *environment = nullptr, unsigned depth = 0)
    {
      if (depth > 16) return std::nullopt;
      const auto replace_all = [&](std::string_view token, const std::string &replacement)
      {
        std::size_t position = 0;
        while ((position = value.find(token, position)) != std::string::npos)
        {
          value.replace(position, token.size(), replacement);
          position += replacement.size();
        }
      };
      replace_all("${sourceDir}", root.string());
      replace_all("${sourceParentDir}", root.parent_path().string());
      replace_all("${sourceDirName}", root.filename().string());
      replace_all("${fileDir}", fileDir.string());
      replace_all("${presetName}", std::string{presetName});
      replace_all("${generator}", std::string{generator});
#ifdef _WIN32
      replace_all("${hostSystemName}", "Windows");
      replace_all("${pathListSep}", ";");
#elif defined(__APPLE__)
      replace_all("${hostSystemName}", "Darwin");
      replace_all("${pathListSep}", ":");
#else
      replace_all("${hostSystemName}", "Linux");
      replace_all("${pathListSep}", ":");
#endif
      replace_all("${dollar}", "\x1F");
      for (const std::string_view prefix : {"$env{", "$penv{"})
      {
        std::size_t position = 0;
        while ((position = value.find(prefix, position)) != std::string::npos)
        {
          const auto end = value.find('}', position + prefix.size());
          if (end == std::string::npos) return std::nullopt;
          const auto name = value.substr(position + prefix.size(), end - position - prefix.size());
          std::string replacement;
          if (prefix == "$env{" && environment && environment->contains(name))
          {
            const auto &configured = (*environment)[name];
            if (!configured.is_null())
            {
              if (!configured.is_string()) return std::nullopt;
              const auto expanded = expand_path_macros(configured.get<std::string>(),
                  root, fileDir, presetName, generator, environment, depth + 1);
              if (!expanded) return std::nullopt;
              replacement = *expanded;
            }
          }
          else if (const auto inherited = vix::env::get(name))
            replacement = inherited.value();
          value.replace(position, end - position + 1, replacement);
          position += replacement.size();
        }
      }
      if (value.find("${") != std::string::npos || value.find("$env{") != std::string::npos ||
          value.find("$penv{") != std::string::npos)
        return std::nullopt;
      replace_all("\x1F", "$");
      return value;
    }

    void record_environment_references(Catalog &catalog, std::string_view bytes)
    {
      for (const std::string_view prefix : {"$env{", "$penv{"})
      {
        std::size_t position = 0;
        while ((position = bytes.find(prefix, position)) != std::string_view::npos)
        {
          const auto end = bytes.find('}', position + prefix.size());
          if (end == std::string_view::npos) break;
          const auto name = bytes.substr(position + prefix.size(), end - position - prefix.size());
          append_field(catalog.identity, name);
          append_field(catalog.identity, environment_value(name));
          position = end + 1;
        }
      }
    }

    void load_file(Catalog &catalog, const fs::path &candidate)
    {
      if (!catalog.error.empty()) return;
      std::error_code ec;
      const auto path = fs::weakly_canonical(candidate, ec);
      if (ec || !catalog.visited.insert(path).second) return;
      if (catalog.visited.size() > 64)
      {
        catalog.error = "CMake preset include graph exceeds 64 files";
        return;
      }
      std::ifstream input(path, std::ios::binary);
      if (!input)
      {
        catalog.error = "CMake preset file cannot be read: " + path.string();
        return;
      }
      const std::string bytes{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
      const auto document = Json::parse(bytes, nullptr, false, true);
      if (document.is_discarded() || !document.is_object())
      {
        catalog.error = "CMake preset file is not valid JSON: " + path.string();
        return;
      }
      append_field(catalog.identity, path.string());
      append_field(catalog.identity, bytes);
      record_environment_references(catalog, bytes);
      if (document.contains("include"))
      {
        if (!document["include"].is_array())
        {
          catalog.error = "CMake preset include must be an array: " + path.string();
          return;
        }
        for (const auto &entry : document["include"])
        {
          if (!entry.is_string())
          {
            catalog.error = "CMake preset include path must be a string: " + path.string();
            return;
          }
          const auto expanded = expand_path_macros(entry.get<std::string>(), catalog.root,
                                                   path.parent_path());
          if (!expanded)
          {
            catalog.error = "CMake preset include path has an unsupported macro: " + path.string();
            return;
          }
          const fs::path included{*expanded};
          load_file(catalog, included.is_absolute() ? included : path.parent_path() / included);
        }
      }
      if (document.contains("configurePresets"))
      {
        if (!document["configurePresets"].is_array())
        {
          catalog.error = "CMake configurePresets must be an array: " + path.string();
          return;
        }
        for (const auto &preset : document["configurePresets"])
          if (preset.is_object() && preset.value("name", Json{}).is_string())
          {
            const auto name = preset["name"].get<std::string>();
            if (!catalog.presets.emplace(name, preset).second)
            {
              catalog.error = "Duplicate CMake configure preset: " + name;
              return;
            }
            catalog.presetDirectories.emplace(name, path.parent_path());
          }
      }
    }

    std::vector<std::string> inherited_names(const Json &preset)
    {
      std::vector<std::string> names;
      if (!preset.contains("inherits")) return names;
      const auto &value = preset["inherits"];
      if (value.is_string()) names.push_back(value.get<std::string>());
      else if (value.is_array())
        for (const auto &item : value)
          if (item.is_string()) names.push_back(item.get<std::string>());
      return names;
    }

    bool merge_preset(const Catalog &catalog, const std::string &name,
                      std::set<std::string> &active, Json &merged,
                      fs::path &toolchainDirectory, fs::path &compilerDirectory)
    {
      const auto found = catalog.presets.find(name);
      if (found == catalog.presets.end() || !active.insert(name).second) return false;
      const auto parents = inherited_names(found->second);
      for (auto it = parents.rbegin(); it != parents.rend(); ++it)
        if (!merge_preset(catalog, *it, active, merged,
                          toolchainDirectory, compilerDirectory)) return false;
      for (const auto &field : {"generator", "toolchainFile"})
        if (found->second.contains(field)) merged[field] = found->second[field];
      if (found->second.contains("toolchainFile"))
        toolchainDirectory = catalog.presetDirectories.at(name);
      if (found->second.contains("cacheVariables") && found->second["cacheVariables"].is_object())
      {
        for (auto it = found->second["cacheVariables"].begin();
             it != found->second["cacheVariables"].end(); ++it)
          merged["cacheVariables"][it.key()] = it.value();
        if (found->second["cacheVariables"].contains("CMAKE_TOOLCHAIN_FILE") &&
            !merged.contains("toolchainFile"))
          toolchainDirectory = catalog.presetDirectories.at(name);
        if (found->second["cacheVariables"].contains("CMAKE_CXX_COMPILER"))
          compilerDirectory = catalog.presetDirectories.at(name);
      }
      if (found->second.contains("environment") && found->second["environment"].is_object())
        for (auto it = found->second["environment"].begin();
             it != found->second["environment"].end(); ++it)
          merged["environment"][it.key()] = it.value();
      active.erase(name);
      return true;
    }

    std::optional<std::string> cache_string(const Json &cache, std::string_view name)
    {
      const auto found = cache.find(std::string{name});
      if (found == cache.end() || found->is_null()) return std::nullopt;
      if (found->is_string()) return found->get<std::string>();
      if (found->is_object() && found->contains("value") && (*found)["value"].is_string())
        return (*found)["value"].get<std::string>();
      return std::nullopt;
    }
  }

  ExternalConfigurePresetResult resolve_external_configure_preset(
      const fs::path &projectRoot, std::string_view requested,
      std::string_view defaultGenerator, std::string_view defaultBuildType)
  {
    Catalog catalog;
    catalog.root = projectRoot;
    std::error_code ec;
    for (const auto &name : {"CMakePresets.json", "CMakeUserPresets.json"})
      if (fs::exists(projectRoot / name, ec) && !ec)
        load_file(catalog, projectRoot / name);
    if (!catalog.error.empty()) return {std::nullopt, std::move(catalog.error)};
    std::string selected{requested};
    if (!catalog.presets.contains(selected))
    {
      const std::vector<std::string_view> alternatives =
        requested == "release" ? std::vector<std::string_view>{"Release"} :
        requested == "dev-ninja" || requested == "dev" ?
          std::vector<std::string_view>{"Debug", "debug"} : std::vector<std::string_view>{};
      for (const auto alternative : alternatives)
        if (catalog.presets.contains(std::string{alternative}))
        { selected = alternative; break; }
    }
    if (!catalog.presets.contains(selected)) return {};
    Json merged = Json::object();
    merged["cacheVariables"] = Json::object();
    merged["environment"] = Json::object();
    std::set<std::string> active;
    fs::path toolchainDirectory = projectRoot;
    fs::path compilerDirectory = projectRoot;
    if (!merge_preset(catalog, selected, active, merged,
                      toolchainDirectory, compilerDirectory))
      return {std::nullopt, "CMake preset has an unresolved or cyclic inheritance: " + selected};
    if (catalog.presets.at(selected).value("hidden", false))
      return {std::nullopt, "Hidden CMake configure preset cannot be selected: " + selected};
    ExternalConfigurePreset preset;
    preset.name = selected;
    preset.generator = std::string{defaultGenerator};
    preset.buildType = std::string{defaultBuildType};
    if (merged.contains("generator") && merged["generator"].is_string())
    {
      preset.generator = merged["generator"].get<std::string>();
      preset.generatorSpecified = true;
    }
    const auto &cache = merged["cacheVariables"];
    for (auto it = cache.begin(); it != cache.end(); ++it)
      preset.cacheVariables.insert(it.key());
    if (const auto buildType = cache_string(cache, "CMAKE_BUILD_TYPE"))
      preset.buildType = *buildType;
    std::optional<std::string> toolchain;
    if (merged.contains("toolchainFile") && merged["toolchainFile"].is_string())
      toolchain = merged["toolchainFile"].get<std::string>();
    else toolchain = cache_string(cache, "CMAKE_TOOLCHAIN_FILE");
    if (toolchain)
    {
      const auto expanded = expand_path_macros(*toolchain, projectRoot, toolchainDirectory,
          selected, preset.generator, &merged["environment"]);
      if (!expanded)
        return {std::nullopt, "CMake preset toolchain path cannot be resolved for cache identity: " + selected};
      fs::path path{*expanded};
      preset.toolchainFile = path.lexically_normal();
      if (path.is_relative())
      {
        std::error_code pathError;
        preset.requiresFreshConfigure = !fs::is_regular_file(projectRoot / path, pathError) ||
                                         static_cast<bool>(pathError);
      }
      // CMake versions differ in how inherited ${fileDir} is evaluated.
      // Observe both plausible files so neither can change behind a context.
      if (toolchain->find("${fileDir}") != std::string::npos &&
          toolchainDirectory != catalog.presetDirectories.at(selected))
      {
        const auto alternate = expand_path_macros(*toolchain, projectRoot,
            catalog.presetDirectories.at(selected), selected, preset.generator,
            &merged["environment"]);
        if (alternate)
          preset.alternateToolchainFile = fs::path{*alternate}.lexically_normal();
      }
    }
    if (const auto compiler = cache_string(cache, "CMAKE_CXX_COMPILER"))
    {
      const auto expanded = expand_path_macros(*compiler, projectRoot, compilerDirectory,
          selected, preset.generator, &merged["environment"]);
      if (!expanded)
        return {std::nullopt, "CMake preset compiler path cannot be resolved for cache identity: " + selected};
      preset.cxxCompiler = *expanded;
      if (compiler->find("${fileDir}") != std::string::npos &&
          compilerDirectory != catalog.presetDirectories.at(selected))
        preset.alternateCxxCompiler = expand_path_macros(
            *compiler, projectRoot, catalog.presetDirectories.at(selected),
            selected, preset.generator, &merged["environment"]);
    }
    preset.inputIdentity = vix::cli::util::hex64(vix::cli::util::fnv1a64_str(
        catalog.identity, 14695981039346656037ULL));
    return {std::move(preset), {}};
  }

  std::optional<std::string> external_environment_value(std::string_view name)
  {
    const auto value = vix::env::get(name);
    if (!value) return std::nullopt;
    return value.value();
  }

  std::string external_cmake_environment_identity(
      std::string_view contents, bool generatorEnvironmentRelevant)
  {
    std::string identity;
    for (const auto name : {"CC", "CXX", "CMAKE_TOOLCHAIN_FILE",
                            "CMAKE_PREFIX_PATH", "CMAKE_FIND_ROOT_PATH", "PKG_CONFIG_PATH",
                            "VCPKG_ROOT", "VCPKG_INSTALLED_DIR", "VCPKG_TARGET_TRIPLET",
                            "VCPKG_HOST_TRIPLET", "VCPKG_DEFAULT_TRIPLET"})
    {
      append_field(identity, name);
      append_field(identity, environment_value(name));
    }
    if (generatorEnvironmentRelevant)
    {
      append_field(identity, "CMAKE_GENERATOR");
      append_field(identity, environment_value("CMAKE_GENERATOR"));
    }
    std::size_t position = 0;
    while ((position = contents.find("$ENV{", position)) != std::string_view::npos)
    {
      const auto end = contents.find('}', position + 5);
      if (end == std::string_view::npos) break;
      const auto name = contents.substr(position + 5, end - position - 5);
      append_field(identity, name);
      append_field(identity, environment_value(name));
      position = end + 1;
    }
    return identity;
  }
}
