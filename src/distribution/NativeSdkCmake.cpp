#include <vix/cli/distribution/NativeSdkCmake.hpp>
#include <vix/cli/project/native/SdkComponentContract.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/project/native/Validation.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeCompileUsage.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/detail/PortableOutputPath.hpp>
#include "NativeCmakeText.hpp"
#include "NativeSdkCompatibility.hpp"
#include <algorithm>
#include <stdexcept>

namespace vix::cli::distribution
{
  namespace n = vix::engine::native;
  namespace p = vix::cli::project::native;
  namespace
  {
    [[noreturn]] void reject(std::string message)
    { throw std::runtime_error("native SDK CMake projection: " + std::move(message)); }
    using cmake_detail::Text;
    using cmake_detail::literal;
    void relative_path(std::string_view value)
    {
      if (value.size() > 4096 || n::detail::portable_output_path_issue(value))
        reject("SDK file and include locators must be bounded portable relative paths");
    }
    void property(Text &text, const std::string &target, std::string_view name,
        std::string_view value, bool prefix = false, bool list = true)
    {
      text.append("_vix_native_sdk_property(" + target + " " + std::string{name} + " " + literal(value) +
          (prefix ? " TRUE" : " FALSE") + (list ? " TRUE)\n" : " FALSE)\n"));
    }
    using cmake_detail::runtime_name;
  }

  Result<std::map<std::string, std::string>> project_native_sdk_cmake(
      const NativeSdkExport &sdk, const n::Version &version)
  try
  {
    if (!p::valid_semver(version) || sdk.project.format != 2 || sdk.project.targets.size() > 4096 ||
        sdk.files.size() > 100000 || sdk.components.empty() || sdk.components.size() > p::sdkComponentContracts.size())
      reject("version or native inventory is invalid or excessive");
    const auto validation = n::validate_native_project(sdk.project);
    if (!validation.valid()) reject(validation.issues.front().message);
    const auto platform = n::native_source_platform_from_compiler_target(sdk.toolchain.compilerTarget);
    if (!platform.operatingSystem || !platform.architecture) reject("observed SDK platform is incomplete");
    const bool msvc = sdk.toolchain.compilerFamily == "msvc";
    const auto system = *platform.operatingSystem;
    const std::string os = system == n::NativeOperatingSystem::windows ? "Windows" :
        system == n::NativeOperatingSystem::macos ? "Darwin" : system == n::NativeOperatingSystem::linux_ ? "Linux" :
        system == n::NativeOperatingSystem::android ? "Android" : "WASI";
    const auto document = p::serialize_native_manifest(p::NativeProject{sdk.project});
    if (!document.valid()) reject("native inventory cannot be serialized");
    const auto versionText = std::to_string(version.major) + '.' + std::to_string(version.minor) + '.' +
        std::to_string(version.patch) + (version.prerelease ? '-' + *version.prerelease : "");
    std::string identity = *document.text + '\n' + versionText;
    std::map<std::string, std::string> names;
    std::vector<std::pair<std::string, std::string>> aliases;
    for (const auto &target : sdk.project.targets)
      names.emplace(target.name, "vix::native_sdk_" + vix::engine::sha256_hex(target.name));
    for (const auto &[component, target] : sdk.components)
    {
      const auto *contract = p::find_sdk_component(component);
      if (!contract || !names.contains(target)) reject("component is not an existing official SDK target");
      if (names.at(target).starts_with("vix::native_sdk_")) names.at(target) = std::string{contract->cmakeTarget};
      else if (names.at(target) != contract->cmakeTarget) aliases.emplace_back(contract->cmakeTarget, names.at(target));
      identity += '\n' + component + '=' + target;
    }
    if (sdk.compatibilityTargets.size() > 128) reject("compatibility target inventory exceeds its budget");
    for (const auto &[alias, target] : sdk.compatibilityTargets)
    {
      if (!names.contains(target) || !detail::valid_sdk_compatibility_name(alias))
        reject("compatibility target alias is invalid");
      aliases.emplace_back(alias, names.at(target));
      identity += '\n' + alias + '=' + target;
    }
    Text config, targets, versionFile;
    config.append("# Generated from verified native SDK results.\nif(CMAKE_VERSION VERSION_LESS 3.23)\n"
        "  message(FATAL_ERROR \"Vix SDK packages require CMake 3.23 or newer\")\nendif()\n"
        "get_filename_component(_VIX_NATIVE_SDK_PREFIX \"${CMAKE_CURRENT_LIST_DIR}/../../..\" ABSOLUTE)\n"
        "set(Vix_FOUND TRUE)\nset(Vix_VERSION " + literal(versionText) + ")\n"
        "if(NOT CMAKE_SYSTEM_NAME STREQUAL " + literal(os) + ")\n"
        "  message(FATAL_ERROR \"Vix SDK target operating system differs from the consumer\")\nendif()\n");
    if (sdk.toolchain.dataLayout.pointerBytes != 0)
      config.append("if(DEFINED CMAKE_SIZEOF_VOID_P AND NOT CMAKE_SIZEOF_VOID_P EQUAL " +
          std::to_string(sdk.toolchain.dataLayout.pointerBytes) + ")\n"
          "  message(FATAL_ERROR \"Vix SDK target pointer width differs from the consumer\")\nendif()\n");
    const std::string architecture{n::to_string(*platform.architecture)};
    const std::string processor = architecture == "x86_64" ? "^(x86_64|amd64|x64)$" :
        architecture == "aarch64" ? "^(arm64|aarch64)$" :
        architecture == "i686" ? "^(x86|i[3-6]86)$" : architecture == "arm" ? "^(arm|armv7|armv7a|armv7l)$" :
        architecture == "riscv64" ? "^riscv64$" : architecture == "wasm32" ? "^wasm32$" :
        architecture == "wasm64" ? "^wasm64$" : "";
    if (processor.empty()) reject("SDK architecture has no qualified CMake spelling");
    config.append("set(_vix_native_processor \"${CMAKE_SYSTEM_PROCESSOR}\")\n"
        "if(APPLE AND CMAKE_OSX_ARCHITECTURES)\n  set(_vix_native_processor \"${CMAKE_OSX_ARCHITECTURES}\")\nendif()\n"
        "string(TOLOWER \"${_vix_native_processor}\" _vix_native_processor)\n"
        "if(NOT _vix_native_processor MATCHES " + literal(processor) + ")\n"
        "  message(FATAL_ERROR \"Vix SDK target architecture differs from the consumer\")\nendif()\n");
    if (msvc)
      config.append("if(NOT MSVC)\n  message(FATAL_ERROR \"Vix SDK requires a compatible MSVC compiler dialect\")\nendif()\n");
    config.append("include(CMakeFindDependencyMacro)\n");
    config.append("set(_VIX_NATIVE_SDK_SELECTED)\n");
    for (const auto &[component, target] : sdk.components)
    {
      const auto *contract = p::find_sdk_component(component);
      const bool optional = component == "TLS" || component == "HTTP" || component == "HTTPS";
      const auto closure = n::resolve_target_closure(sdk.project.targets, {target}, false);
      if (!closure.valid()) reject(closure.issues.front());
      if (optional) config.append("if(" + literal(contract->cmakeComponent) + " IN_LIST Vix_FIND_COMPONENTS)\n");
      for (const auto &dependency : closure.selected)
        config.append("list(APPEND _VIX_NATIVE_SDK_SELECTED " + literal(dependency) + ")\n");
      if (optional) config.append("endif()\n");
    }
    config.append("list(REMOVE_DUPLICATES _VIX_NATIVE_SDK_SELECTED)\n");
    targets.append(R"(# Generated compatibility targets; vix.toml owns the native graph.
function(_vix_native_sdk_property target property value prefix list)
  if(prefix)
    string(CONCAT value "${_VIX_NATIVE_SDK_PREFIX}/" "${value}")
  endif()
  if(list)
    string(REPLACE "$<" "$<1:$><" value "${value}")
    string(REPLACE ";" "\\;" value "${value}")
  endif()
  if(list)
    set_property(TARGET "${target}" APPEND PROPERTY "${property}" "${value}")
  else()
    set_property(TARGET "${target}" PROPERTY "${property}" "${value}")
  endif()
endfunction()
set(_vix_native_new_targets)
)");
    std::optional<std::string> crt;
    for (const auto &target : sdk.project.targets)
    {
      if (target.kind != n::TargetKind::interface_library && !n::native_target_is_imported(target))
        reject("compatibility targets must be imported or interface libraries");
      const auto &name = names.at(target.name);
      targets.append("if(" + literal(target.name) + " IN_LIST _VIX_NATIVE_SDK_SELECTED)\n"
          "if(TARGET " + name + ")\nget_target_property(_vix_native_owner " + name + " _VIX_NATIVE_SDK_OWNER)\n"
          "if(NOT _vix_native_owner STREQUAL _VIX_NATIVE_SDK_IDENTITY)\n"
          "message(FATAL_ERROR \"Vix SDK target already belongs to another provider\")\nendif()\nelse()\n");
      targets.append("add_library(" + name + (target.kind == n::TargetKind::interface_library ? " INTERFACE" :
          target.kind == n::TargetKind::static_library ? " STATIC" : " SHARED") + " IMPORTED GLOBAL)\n");
      targets.append("set_property(TARGET " + name + " PROPERTY _VIX_NATIVE_SDK_OWNER \"${_VIX_NATIVE_SDK_IDENTITY}\")\n"
          "list(APPEND _vix_native_new_targets " + literal(target.name) + ")\n");
      // Imported targets are implicitly system targets in CMake. The native
      // graph's explicit system roots, rather than that default, own this choice.
      property(targets, name, "IMPORTED_NO_SYSTEM", "TRUE", false, false);
      if (target.artifact)
      {
        relative_path(*target.artifact);
        const bool dll = target.kind == n::TargetKind::shared_library && system == n::NativeOperatingSystem::windows;
        property(targets, name, dll ? "IMPORTED_IMPLIB" : "IMPORTED_LOCATION", *target.artifact, true, false);
        if (dll)
        {
          if (!target.runtime || !target.runtime->file) reject("Windows shared import lacks its runtime image");
          relative_path(*target.runtime->file);
          property(targets, name, "IMPORTED_LOCATION", *target.runtime->file, true, false);
        }
        if (target.language) property(targets, name, "IMPORTED_LINK_INTERFACE_LANGUAGES",
            *target.language == n::NativeLanguage::c ? "C" : "CXX");
      }
      targets.append("endif()\nendif()\n");
    }
    for (const auto &[alias, original] : aliases)
      targets.append("if(TARGET " + original + ")\nif(TARGET " + alias + ")\n"
          "get_target_property(_vix_native_alias " + alias + " ALIASED_TARGET)\n"
          "if(NOT _vix_native_alias STREQUAL " + literal(original) + ")\n"
          "message(FATAL_ERROR \"Vix SDK alias already belongs to another provider\")\nendif()\nelse()\n"
          "add_library(" + alias + " ALIAS " + original + ")\nendif()\nendif()\n");
    std::map<std::string, std::vector<std::string>> runtimeClosures;
    const auto runtimeLibraries = [&](const std::string &root) -> const std::vector<std::string> & {
      const auto [entry, inserted] = runtimeClosures.try_emplace(root);
      if (inserted)
      {
        const auto runtime = n::resolve_target_closure(sdk.project.targets, {root}, false);
        if (!runtime.valid()) reject(runtime.issues.front());
        for (const auto &dependency : sdk.project.targets)
          if (dependency.kind == n::TargetKind::shared_library && runtime.selected.contains(dependency.name))
            entry->second.push_back(names.at(dependency.name));
      }
      return entry->second;
    };
    for (const auto &target : sdk.project.targets)
    {
      const auto &name = names.at(target.name);
      bool threads = false;
      targets.append("if(" + literal(target.name) + " IN_LIST _vix_native_new_targets)\n");
      config.append("if(" + literal(target.name) + " IN_LIST _VIX_NATIVE_SDK_SELECTED)\n");
      for (const auto &include : target.includes)
        if (include.visibility != n::UsageVisibility::private_)
          for (const auto &path : include.paths)
          {
            relative_path(path); property(targets, name, "INTERFACE_INCLUDE_DIRECTORIES", path, true);
            if (include.system) property(targets, name, "INTERFACE_SYSTEM_INCLUDE_DIRECTORIES", path, true);
          }
      for (const auto &definition : target.definitions)
        if (definition.visibility != n::UsageVisibility::private_)
          for (const auto &value : definition.values) property(targets, name, "INTERFACE_COMPILE_DEFINITIONS", value);
      if (target.cxxStandard) property(targets, name, "INTERFACE_COMPILE_FEATURES",
          *target.cxxStandard == n::CxxStandard::cxx20 ? "cxx_std_20" : "cxx_std_23");
      if (target.cStandard) property(targets, name, "INTERFACE_COMPILE_FEATURES",
          *target.cStandard == n::CStandard::c99 ? "c_std_99" : *target.cStandard == n::CStandard::c11 ? "c_std_11" : "c_std_17");
      for (const auto &requirement : target.compileRequirements)
      {
        if (requirement.visibility == n::UsageVisibility::private_) continue;
        const auto admitted = n::native_compile_usage_arguments(requirement.options, n::NativeLanguage::cxx, sdk.toolchain.compilerFamily);
        if (!admitted.valid()) reject(admitted.issue);
        auto options = requirement.options;
        if (options.pic) property(targets, name, "INTERFACE_POSITION_INDEPENDENT_CODE", *options.pic ? "TRUE" : "FALSE", false, false);
        options.pic.reset();
        if (options.msvcRuntime)
        {
          const auto value = runtime_name(*options.msvcRuntime);
          if (crt && *crt != value) reject("SDK usage requires incompatible MSVC runtimes");
          crt = value;
          property(targets, name, "INTERFACE_VIX_MSVC_RUNTIME_LIBRARY", value, false, false);
          property(targets, name, "COMPATIBLE_INTERFACE_STRING", "VIX_MSVC_RUNTIME_LIBRARY");
          options.msvcRuntime.reset();
        }
        for (const auto language : {n::NativeLanguage::c, n::NativeLanguage::cxx})
        {
          const auto usage = n::native_compile_usage_arguments(options, language, sdk.toolchain.compilerFamily);
          if (!usage.valid()) reject(usage.issue);
          for (const auto &argument : usage.arguments)
            targets.append("set_property(TARGET " + name + " APPEND PROPERTY INTERFACE_COMPILE_OPTIONS \"$<$<COMPILE_LANGUAGE:" +
                (language == n::NativeLanguage::c ? "C" : "CXX") + ">:" + argument + ">\")\n");
        }
      }
      const auto link = [&](const std::string &value, n::UsageVisibility visibility) {
        if (visibility == n::UsageVisibility::private_ && target.kind != n::TargetKind::static_library) return;
        targets.append("set_property(TARGET " + name + " APPEND PROPERTY INTERFACE_LINK_LIBRARIES \"" +
            (visibility == n::UsageVisibility::private_ ? "$<LINK_ONLY:" + value + '>' : value) + "\")\n");
      };
      for (const auto &use : target.uses)
      {
        if (target.kind == n::TargetKind::shared_library && use.visibility == n::UsageVisibility::private_)
        {
          for (const auto &dependency : runtimeLibraries(use.target))
            property(targets, name, "IMPORTED_LINK_DEPENDENT_LIBRARIES", dependency);
        }
        else link(names.at(use.target), use.visibility);
      }
      for (const auto &requirement : target.systemRequirements)
      {
        if (requirement.visibility == n::UsageVisibility::private_ && target.kind != n::TargetKind::static_library) continue;
        switch (requirement.kind)
        {
        case n::SystemRequirementKind::threads: threads = true; link("Threads::Threads", requirement.visibility); break;
        case n::SystemRequirementKind::math: if (!msvc) link("m", requirement.visibility); break;
        case n::SystemRequirementKind::dynamic_loader: link("${CMAKE_DL_LIBS}", requirement.visibility); break;
        case n::SystemRequirementKind::apple_framework:
        {
          if (system != n::NativeOperatingSystem::macos || !n::is_valid_framework_name(requirement.name))
            reject("invalid framework requirement");
          const auto variable = "_vix_native_framework_" + vix::engine::sha256_hex(requirement.name);
          config.append("find_library(" + variable + " NAMES " + literal(requirement.name) + " REQUIRED)\n");
          link("${" + variable + '}', requirement.visibility); break;
        }
        default: if (!msvc) reject("Windows system requirement requires an MSVC SDK");
          link(std::string{n::to_string(requirement.kind)}, requirement.visibility); break;
        }
      }
      if (threads) config.append("find_dependency(Threads REQUIRED)\n");
      config.append("endif()\n");
      targets.append("endif()\n");
    }
    if (crt)
    {
      config.append("set(Vix_MSVC_RUNTIME_LIBRARY " + literal(*crt) + ")\n"
          "if(DEFINED CMAKE_MSVC_RUNTIME_LIBRARY)\n"
          "  if(NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL Vix_MSVC_RUNTIME_LIBRARY)\n"
          "    message(FATAL_ERROR \"Vix SDK requires CMAKE_MSVC_RUNTIME_LIBRARY=${Vix_MSVC_RUNTIME_LIBRARY}; opaque runtime expressions are not certified\")\n"
          "  endif()\nelseif(CMAKE_CONFIGURATION_TYPES)\n"
          "  message(FATAL_ERROR \"Set CMAKE_MSVC_RUNTIME_LIBRARY=${Vix_MSVC_RUNTIME_LIBRARY} for this single-runtime Vix SDK\")\n"
          "else()\n  set(_vix_default_crt MultiThreadedDLL)\n"
          "  if(CMAKE_BUILD_TYPE STREQUAL \"Debug\")\n    set(_vix_default_crt MultiThreadedDebugDLL)\n  endif()\n"
          "  if(NOT _vix_default_crt STREQUAL Vix_MSVC_RUNTIME_LIBRARY)\n"
          "    message(FATAL_ERROR \"Vix SDK requires CMAKE_MSVC_RUNTIME_LIBRARY=${Vix_MSVC_RUNTIME_LIBRARY}\")\n  endif()\nendif()\n");
    }
    const auto verifyFile = [&](const std::string &path, const std::string &sha) {
      config.append("string(CONCAT _vix_native_file \"${_VIX_NATIVE_SDK_PREFIX}/\" " + literal(path) + ")\n"
          "if(NOT EXISTS \"${_vix_native_file}\" OR IS_DIRECTORY \"${_vix_native_file}\")\n"
          "  message(FATAL_ERROR \"Vix SDK inventory file is missing: ${_vix_native_file}\")\nendif()\n"
          "file(SHA256 \"${_vix_native_file}\" _vix_native_sha)\nif(NOT _vix_native_sha STREQUAL " + literal(sha) + ")\n"
          "  message(FATAL_ERROR \"Vix SDK inventory content changed: ${_vix_native_file}\")\nendif()\n");
    };
    verifyFile("vix.toml", vix::engine::sha256_hex(*document.text));
    std::size_t inventoryNameBytes = 0;
    for (const auto &file : sdk.files)
    {
      relative_path(file.destination);
      if (file.destination.size() > 16u * 1024u * 1024u - inventoryNameBytes) reject("inventory names exceed their 16 MiB budget");
      inventoryNameBytes += file.destination.size();
      if (file.sha256.size() != 64 || !std::all_of(file.sha256.begin(), file.sha256.end(), [](char byte) {
            return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f'); })) reject("invalid inventory SHA-256");
      identity += '\n' + file.destination + ':' + file.sha256;
      verifyFile(file.destination, file.sha256);
    }
    const auto digest = vix::engine::sha256_hex(identity);
    config.append("get_property(_vix_previous_prefix GLOBAL PROPERTY _VIX_NATIVE_SDK_PREFIX)\n"
        "get_property(_vix_previous_identity GLOBAL PROPERTY _VIX_NATIVE_SDK_IDENTITY)\n"
        "if(_vix_previous_prefix)\n"
        "  if(NOT _vix_previous_prefix STREQUAL _VIX_NATIVE_SDK_PREFIX OR NOT _vix_previous_identity STREQUAL " + literal(digest) + ")\n"
        "    message(FATAL_ERROR \"Conflicting Vix SDK providers in one CMake build\")\n  endif()\nelse()\n"
        "  set_property(GLOBAL PROPERTY _VIX_NATIVE_SDK_PREFIX \"${_VIX_NATIVE_SDK_PREFIX}\")\n"
        "  set_property(GLOBAL PROPERTY _VIX_NATIVE_SDK_IDENTITY " + literal(digest) + ")\nendif()\n"
        "set(_VIX_NATIVE_SDK_IDENTITY " + literal(digest) + ")\n"
        "include(\"${CMAKE_CURRENT_LIST_DIR}/VixTargets.cmake\")\n");
    for (const auto &contract : p::sdkComponentContracts)
      config.append("set(Vix_" + std::string{contract.cmakeComponent} + "_FOUND " +
          (sdk.components.contains(std::string{contract.name}) ? "TRUE" : "FALSE") + ")\n");
    config.append(R"(foreach(_vix_component IN LISTS Vix_FIND_COMPONENTS)
  if(NOT Vix_${_vix_component}_FOUND AND Vix_FIND_REQUIRED_${_vix_component})
    set(Vix_FOUND FALSE)
    set(Vix_NOT_FOUND_MESSAGE "Vix SDK component is unavailable: ${_vix_component}")
  endif()
endforeach()
)");
    versionFile.append("set(PACKAGE_VERSION " + literal(versionText) + ")\n"
        "set(PACKAGE_VERSION_COMPATIBLE FALSE)\nset(PACKAGE_VERSION_EXACT FALSE)\n"
        "if(PACKAGE_FIND_VERSION_MAJOR EQUAL " + std::to_string(version.major) + " AND NOT PACKAGE_VERSION VERSION_LESS PACKAGE_FIND_VERSION)\n"
        "  set(PACKAGE_VERSION_COMPATIBLE TRUE)\nendif()\n"
        "if(PACKAGE_FIND_VERSION STREQUAL PACKAGE_VERSION)\n  set(PACKAGE_VERSION_EXACT TRUE)\nendif()\n");
    versionFile.append(R"(if(PACKAGE_FIND_VERSION_RANGE)
  if(PACKAGE_FIND_VERSION_RANGE_MAX STREQUAL "EXCLUDE" AND NOT PACKAGE_VERSION VERSION_LESS PACKAGE_FIND_VERSION_MAX)
    set(PACKAGE_VERSION_COMPATIBLE FALSE)
  elseif(PACKAGE_FIND_VERSION_RANGE_MAX STREQUAL "INCLUDE" AND PACKAGE_VERSION VERSION_GREATER PACKAGE_FIND_VERSION_MAX)
    set(PACKAGE_VERSION_COMPATIBLE FALSE)
  endif()
endif()
)");
    // CMake's numeric package requests cannot name a semantic prerelease.
    // An unversioned candidate lookup remains possible, but must not satisfy
    // a request for an already released stable SDK version.
    if (version.prerelease)
      versionFile.append("set(PACKAGE_VERSION_COMPATIBLE FALSE)\nset(PACKAGE_VERSION_EXACT FALSE)\n"
          "set(PACKAGE_VERSION_UNSUITABLE FALSE)\n"
          "if(DEFINED PACKAGE_FIND_VERSION AND NOT PACKAGE_FIND_VERSION STREQUAL \"\")\n"
          "  set(PACKAGE_VERSION_UNSUITABLE TRUE)\nendif()\n");
    std::map<std::string, std::string> files{{"lib/cmake/Vix/VixConfig.cmake", std::move(config.value)},
        {"lib/cmake/Vix/VixTargets.cmake", std::move(targets.value)},
        {"lib/cmake/Vix/VixConfigVersion.cmake", std::move(versionFile.value)}};
    for (const auto &[component, filename] : std::map<std::string, std::string>{{"TLS", "VixTlsTargets.cmake"},
        {"HTTP", "VixHttpTargets.cmake"}, {"HTTPS", "VixHttpTlsTargets.cmake"}})
      if (sdk.components.contains(component))
        files.emplace("lib/cmake/Vix/" + filename,
            "# Native-generated optional component compatibility entrypoint.\n"
            "set(_vix_saved_components \"${Vix_FIND_COMPONENTS}\")\n"
            "list(APPEND Vix_FIND_COMPONENTS " + std::string{p::find_sdk_component(component)->cmakeComponent} + ")\n"
            "include(\"${CMAKE_CURRENT_LIST_DIR}/VixConfig.cmake\")\n"
            "set(Vix_FIND_COMPONENTS \"${_vix_saved_components}\")\n");
    return {std::move(files), {}};
  }
  catch (const std::exception &error)
  { return {{}, Error{ErrorCode::invalid_distribution, error.what()}}; }
}
