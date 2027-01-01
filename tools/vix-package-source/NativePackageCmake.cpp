#include "NativePackageCmake.hpp"
#include "../../src/distribution/NativeCmakeText.hpp"
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeCompileUsage.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>

namespace vix::cli::project::native::detail
{
  namespace n = vix::engine::native;
  using vix::cli::distribution::cmake_detail::Text;
  using vix::cli::distribution::cmake_detail::literal;
  namespace
  {
    [[noreturn]] void reject(std::string message)
    { throw std::runtime_error("native source CMake projection: " + std::move(message)); }

    bool target_name(std::string_view name)
    {
      if (name.empty() || name.size() > 256) return false;
      while (!name.empty())
      {
        const auto separator = name.find("::");
        const auto part = name.substr(0, separator);
        if (part.empty() || !std::all_of(part.begin(), part.end(), [](unsigned char value) {
              return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
                  (value >= '0' && value <= '9') || value == '_' || value == '-' || value == '.';
            })) return false;
        if (separator == name.npos) return true;
        name.remove_prefix(separator + 2);
      }
      return false;
    }
    std::string visibility(n::UsageVisibility value)
    {
      return value == n::UsageVisibility::public_ ? "PUBLIC" :
          value == n::UsageVisibility::interface_ ? "INTERFACE" : "PRIVATE";
    }
    std::string operating_system(n::NativeOperatingSystem value)
    {
      switch (value)
      {
      case n::NativeOperatingSystem::linux_: return "Linux";
      case n::NativeOperatingSystem::windows: return "Windows";
      case n::NativeOperatingSystem::macos: return "Darwin";
      case n::NativeOperatingSystem::android: return "Android";
      case n::NativeOperatingSystem::wasi: return "WASI";
      }
      reject("unknown operating system");
    }
    template <typename Predicate> void begin_condition(Text &text, const Predicate &predicate)
    {
      if (!predicate.architectures.empty() || !predicate.compilerTargets.empty() || predicate.minimumAndroidApi)
        reject("source compatibility currently requires OS-only predicates; target/architecture/API constraints need an explicit export contract");
      text.append("if(");
      if (predicate.operatingSystems.empty()) text.append("TRUE");
      bool first = true;
      for (const auto system : predicate.operatingSystems)
      {
        if (!first) text.append(" OR ");
        text.append("CMAKE_SYSTEM_NAME STREQUAL " + literal(operating_system(system)));
        first = false;
      }
      text.append(")\n");
    }
    void value(Text &text, std::string_view command, const std::string &target,
        std::string_view scope, std::string_view item, bool path = false)
    {
      text.append("_vix_source_value(" + std::string{command} + ' ' + target + ' ' + std::string{scope} + ' ' +
          literal(item) + (path ? " TRUE)\n" : " FALSE)\n"));
    }
    void requirements(Text &text, Text &config, const std::string &target, const auto &requirements)
    {
      for (const auto &include : requirements.includes)
        for (const auto &path : include.paths)
          value(text, include.system ? "system_include" : "include", target, visibility(include.visibility), path, true);
      for (const auto &definition : requirements.definitions)
        for (const auto &item : definition.values)
          value(text, "definition", target, visibility(definition.visibility), item);
      for (const auto &requirement : requirements.compileRequirements)
      {
        const auto scope = visibility(requirement.visibility);
        const auto constraint = [&](std::string_view key, const std::optional<bool> &setting) {
          if (!setting) return;
          text.append("set_property(TARGET " + target + " APPEND PROPERTY COMPATIBLE_INTERFACE_BOOL " + std::string{key} + ")\n");
          if (requirement.visibility != n::UsageVisibility::interface_)
            text.append("set_property(TARGET " + target + " PROPERTY " + std::string{key} + (*setting ? " TRUE)\n" : " FALSE)\n"));
          if (requirement.visibility != n::UsageVisibility::private_)
            text.append("set_property(TARGET " + target + " PROPERTY INTERFACE_" + std::string{key} + (*setting ? " TRUE)\n" : " FALSE)\n"));
        };
        constraint("VIX_NATIVE_RTTI", requirement.options.rtti);
        constraint("VIX_NATIVE_EXCEPTIONS", requirement.options.exceptions);
        constraint("VIX_NATIVE_ASSERTIONS", requirement.options.assertions);
        for (const auto &family : std::array<std::string_view, 4>{"gcc", "clang", "apple-clang", "msvc"})
        {
          const std::string identifier = family == "gcc" ? "GNU" : family == "clang" ? "Clang" :
              family == "apple-clang" ? "AppleClang" : "MSVC";
          for (const auto language : {n::NativeLanguage::c, n::NativeLanguage::cxx})
          {
            const std::string spelling = language == n::NativeLanguage::c ? "C" : "CXX";
            auto scalarOptions = requirement.options;
            // CMake's runtime property owns CRT flags. Adding a second /MD or
            // /MT option after its default would cause MSVC override warnings.
            if (family == "msvc") scalarOptions.msvcRuntime.reset();
            const auto options = n::native_compile_usage_arguments(scalarOptions, language, family);
            text.append(family == "msvc" ? "if(MSVC)\n" :
                "if(NOT MSVC AND CMAKE_" + spelling + "_COMPILER_ID STREQUAL " + literal(identifier) + ")\n");
            if (family == "msvc" && requirement.options.assertions == true)
              text.append("set(_vix_source_configs ${CMAKE_CONFIGURATION_TYPES} ${CMAKE_BUILD_TYPE})\n"
                  "set(_vix_source_assertion_flags \"${CMAKE_" + spelling + "_FLAGS}\")\n"
                  "foreach(_vix_source_config IN LISTS _vix_source_configs)\n"
                  "string(TOUPPER \"${_vix_source_config}\" _vix_source_config)\n"
                  "string(APPEND _vix_source_assertion_flags \" ${CMAKE_" + spelling + "_FLAGS_${_vix_source_config}}\")\n"
                  "endforeach()\nif(_vix_source_assertion_flags MATCHES \"(^|[ \\t])[-/]D[ \\t]*NDEBUG($|[= \\t])\")\n"
                  "message(FATAL_ERROR \"Native source assertion policy conflicts with consumer NDEBUG flags; MSVC override warnings cannot be suppressed\")\n"
                  "endif()\n");
            if (!options.valid()) text.append("message(FATAL_ERROR " + literal(options.issue) + ")\n");
            else for (const auto &arguments : {options.earlyArguments, options.arguments})
              for (const auto &argument : arguments)
                text.append("target_compile_options(" + target + ' ' + scope + " \"$<$<COMPILE_LANGUAGE:" +
                    spelling + ">:" + argument + ">\")\n");
            text.append("endif()\n");
          }
        }
        if (requirement.options.msvcRuntime)
        {
          const auto runtime = vix::cli::distribution::cmake_detail::runtime_name(*requirement.options.msvcRuntime);
          text.append("if(MSVC)\nset_property(TARGET " + target + " PROPERTY MSVC_RUNTIME_LIBRARY " + literal(runtime) + ")\nendif()\n");
          if (requirement.visibility != n::UsageVisibility::private_)
          {
            const auto guard = "if(MSVC)\nif(NOT DEFINED CMAKE_MSVC_RUNTIME_LIBRARY OR NOT CMAKE_MSVC_RUNTIME_LIBRARY STREQUAL " +
                literal(runtime) + ")\nmessage(FATAL_ERROR " + literal("Source package requires explicit CMAKE_MSVC_RUNTIME_LIBRARY=" + runtime) + ")\nendif()\nendif()\n";
            text.append(guard);
            config.append(guard);
          }
        }
      }
      for (const auto &system : requirements.systemRequirements)
      {
        const auto scope = visibility(system.visibility);
        switch (system.kind)
        {
        case n::SystemRequirementKind::threads:
          text.append("find_package(Threads REQUIRED)\ntarget_link_libraries(" + target + ' ' + scope + " Threads::Threads)\n");
          config.append("find_dependency(Threads REQUIRED)\n"); break;
        case n::SystemRequirementKind::math:
          text.append("if(NOT WIN32)\ntarget_link_libraries(" + target + ' ' + scope + " m)\nendif()\n"); break;
        case n::SystemRequirementKind::dynamic_loader:
          text.append("target_link_libraries(" + target + ' ' + scope + " ${CMAKE_DL_LIBS})\n"); break;
        case n::SystemRequirementKind::apple_framework:
        {
          text.append("if(NOT APPLE)\nmessage(FATAL_ERROR \"Framework requires an Apple target\")\nendif()\n");
          value(text, "link", target, scope, "-framework " + system.name);
          break;
        }
        default:
          text.append("if(NOT WIN32)\nmessage(FATAL_ERROR \"Windows system requirement needs a Windows target\")\nendif()\n");
          value(text, "link", target, scope, n::to_string(system.kind)); break;
        }
      }
    }
  }

  NativePackageCmakeExport project_native_package_cmake(const n::NativeProject &project,
      const std::map<std::string, std::string> &exports,
      const std::map<std::string, std::string> &imports,
      const std::map<std::string, std::string> &nativeImports)
  {
    if (exports.empty() || exports.size() > 256 || imports.size() > 256 || nativeImports.size() > 256 || project.targets.size() > 4096)
      reject("source compatibility requires bounded explicit export/import bindings");
    if (!project.members.empty() || !project.generators.empty() || !project.features.empty() || !project.enabledFeatures.empty())
      reject("source compatibility requires a resolved, feature-projected package model");
    const auto validated = n::validate_native_project(project);
    if (!validated.valid()) reject(validated.issues.front().message);
    std::map<std::string, std::string> names;
    for (const auto &target : project.targets)
      names.emplace(target.name, "_vix_source_" + vix::engine::sha256_hex(project.name + '/' + target.name));
    std::set<std::string> assigned;
    for (const auto &[name, alias] : exports)
      if (!names.contains(name) || !target_name(alias) || !assigned.insert(alias).second)
        reject("invalid or duplicate source CMake export binding");
    for (const auto &[name, alias] : imports)
      if (name.find('/') == name.npos || !target_name(alias)) reject("invalid source CMake import binding");
    for (const auto &[name, alias] : nativeImports)
    {
      const auto target = std::find_if(project.targets.begin(), project.targets.end(), [&](const auto &entry) { return entry.name == name; });
      if (target == project.targets.end() || exports.contains(name) || !target_name(alias) || !assigned.insert(alias).second ||
          target->kind != n::TargetKind::interface_library || !target->sources.empty() || !target->sourceGroups.empty() ||
          !target->uses.empty() || !target->includes.empty() || !target->definitions.empty() || !target->compileRequirements.empty() ||
          !target->systemRequirements.empty() || !target->packageUses.empty() || !target->platformRequirements.empty())
        reject("invalid or nonempty external native CMake boundary");
      names.at(name) = alias;
    }
    Text text, config, installedAliases;
    text.append(R"CMAKE(# Generated from the common native source model; do not edit.
function(_vix_source_value operation target scope value prefix)
  if(prefix)
    string(CONCAT value "${CMAKE_CURRENT_LIST_DIR}/" "${value}")
  endif()
  string(REPLACE "$<" "$<1:$><" value "${value}")
  string(REPLACE ";" "\\;" value "${value}")
  if(operation STREQUAL "include")
    if(scope STREQUAL "PRIVATE")
      target_include_directories("${target}" "${scope}" "${value}")
    else()
      target_include_directories("${target}" "${scope}"
        "$<BUILD_INTERFACE:${value}>" "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
    endif()
  elseif(operation STREQUAL "system_include")
    if(scope STREQUAL "PRIVATE")
      target_include_directories("${target}" SYSTEM "${scope}" "${value}")
    else()
      target_include_directories("${target}" SYSTEM "${scope}"
        "$<BUILD_INTERFACE:${value}>" "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
    endif()
  elseif(operation STREQUAL "definition")
    target_compile_definitions("${target}" "${scope}" "${value}")
  elseif(operation STREQUAL "feature")
    target_compile_features("${target}" "${scope}" "${value}")
  elseif(operation STREQUAL "source")
    target_sources("${target}" "${scope}" "${value}")
  elseif(operation STREQUAL "link")
    target_link_libraries("${target}" "${scope}" "${value}")
  endif()
endfunction()
)CMAKE");
    bool c = false, cxx = false;
    for (const auto &[name, alias] : nativeImports)
    {
      (void)name;
      const auto guard = "if(NOT TARGET " + alias + ")\nmessage(FATAL_ERROR " +
          literal("Native source compatibility requires the explicit external target " + alias) + ")\nendif()\n";
      text.append(guard); config.append(guard);
    }
    for (const auto &target : project.targets)
    {
      if (target.artifact || !target.platformArtifacts.empty() || target.hostTool || target.language ||
          !target.sdkRequirements.empty() || !target.configuredHeaders.empty() || !target.configuredSources.empty() ||
          !target.generatedSources.empty() || !target.generatedIncludes.empty() || !target.generatorUses.empty() ||
          !target.pathDefinitions.empty() || !target.artifactUses.empty() || !target.localUses.empty() ||
          !target.requiresFeatures.empty() || !target.featureUses.empty())
        reject("source target requires an unsupported compatibility contract: " + target.name);
      const auto language = [&](const std::string &source) {
        if (source.ends_with(".c")) c = true;
        else if (source.ends_with(".cpp") || source.ends_with(".cc") || source.ends_with(".cxx") ||
                 source.ends_with(".c++") || source.ends_with(".C")) cxx = true;
        else reject("source extension requires an explicit language export contract: " + source);
      };
      for (const auto &source : target.sources) language(source);
      for (const auto &group : target.sourceGroups) for (const auto &source : group.sources) language(source);
      c = c || target.cStandard.has_value();
      cxx = cxx || target.cxxStandard.has_value();
    }
    std::vector<std::string> languages;
    if (c) languages.emplace_back("C");
    if (cxx || !c) languages.emplace_back("CXX");
    if (c) text.append("enable_language(C)\n");
    if (cxx) text.append("enable_language(CXX)\n");
    if (!c && !cxx) text.append("enable_language(CXX)\n");
    text.append("include(GNUInstallDirs)\n");
    std::set<std::string> publicIncludes;
    const auto exportSet = "vix_source_" + vix::engine::sha256_hex(project.name);
    for (const auto &target : project.targets)
    {
      if (nativeImports.contains(target.name)) continue;
      const auto &name = names.at(target.name);
      if (target.kind == n::TargetKind::executable) reject("source library exports cannot contain executable targets");
      text.append("add_library(" + name + (target.kind == n::TargetKind::interface_library ? " INTERFACE)\n" :
          target.kind == n::TargetKind::static_library ? " STATIC)\n" : " SHARED)\n"));
    }
    for (const auto &target : project.targets)
    {
      if (nativeImports.contains(target.name)) continue;
      const auto &name = names.at(target.name);
      const auto own = target.kind == n::TargetKind::interface_library ? "INTERFACE" : "PUBLIC";
      if (target.kind != n::TargetKind::interface_library)
        text.append("if(MSVC)\ntarget_compile_options(" + name + " PRIVATE " + literal(n::native_msvc_source_encoding_option) + ")\nendif()\n");
      text.append("set_target_properties(" + name + " PROPERTIES CXX_EXTENSIONS OFF C_EXTENSIONS OFF)\n");
      if (target.cxxStandard) value(text, "feature", name, own, *target.cxxStandard == n::CxxStandard::cxx20 ? "cxx_std_20" : "cxx_std_23");
      if (target.cStandard) value(text, "feature", name, own, *target.cStandard == n::CStandard::c99 ? "c_std_99" :
          *target.cStandard == n::CStandard::c11 ? "c_std_11" : "c_std_17");
      const auto property = [&](std::string_view key, std::string_view value) {
        text.append("set_property(TARGET " + name + " PROPERTY " + std::string{key} + ' ' + literal(value) + ")\n");
      };
      if (target.outputName) property("OUTPUT_NAME", *target.outputName);
      if (target.libraryPrefix) property("PREFIX", *target.libraryPrefix);
      if (target.sharedVersion) { property("VERSION", target.sharedVersion->version); property("SOVERSION", target.sharedVersion->abi); }
      if (target.interproceduralOptimization) property("INTERPROCEDURAL_OPTIMIZATION", *target.interproceduralOptimization ? "TRUE" : "FALSE");
      if (target.interproceduralOptimizationProfiles.debug) property("INTERPROCEDURAL_OPTIMIZATION_DEBUG", *target.interproceduralOptimizationProfiles.debug ? "TRUE" : "FALSE");
      if (target.interproceduralOptimizationProfiles.release) property("INTERPROCEDURAL_OPTIMIZATION_RELEASE", *target.interproceduralOptimizationProfiles.release ? "TRUE" : "FALSE");
      for (const auto &source : target.sources) value(text, "source", name, "PRIVATE", source, true);
      for (const auto &group : target.sourceGroups)
      {
        begin_condition(text, group);
        for (const auto &source : group.sources) value(text, "source", name, "PRIVATE", source, true);
        text.append("endif()\n");
      }
      requirements(text, config, name, target);
      for (const auto &group : target.platformRequirements)
      {
        begin_condition(text, group); begin_condition(config, group);
        requirements(text, config, name, group);
        text.append("endif()\n"); config.append("endif()\n");
      }
      for (const auto &use : target.uses) value(text, "link", name, visibility(use.visibility), names.at(use.target));
      for (const auto &use : target.packageUses)
      {
        const auto key = use.requirementAlias + '/' + use.exportName;
        const auto found = imports.find(key);
        if (found == imports.end()) reject("missing explicit source CMake dependency binding: " + key);
        value(text, "link", name, visibility(use.visibility), found->second);
      }
      const auto headers = [&](const auto &groups) {
        for (const auto &include : groups)
          if (include.visibility != n::UsageVisibility::private_)
            publicIncludes.insert(include.paths.begin(), include.paths.end());
      };
      headers(target.includes);
      for (const auto &group : target.platformRequirements) headers(group.includes);
      text.append("install(TARGETS " + name + " EXPORT " + exportSet +
          " RUNTIME DESTINATION \"${CMAKE_INSTALL_BINDIR}\" LIBRARY DESTINATION \"${CMAKE_INSTALL_LIBDIR}\""
          " ARCHIVE DESTINATION \"${CMAKE_INSTALL_LIBDIR}\")\n");
    }
    for (const auto &include : publicIncludes)
      text.append("set(_vix_source_header_root " + literal(include + '/') + ")\n"
          "string(CONCAT _vix_source_header_root \"${CMAKE_CURRENT_LIST_DIR}/\" \"${_vix_source_header_root}\")\n"
          "install(DIRECTORY \"${_vix_source_header_root}\" DESTINATION \"${CMAKE_INSTALL_INCLUDEDIR}\")\n");
    text.append("install(EXPORT " + exportSet +
        " FILE \"${_VIX_SOURCE_PACKAGE_NAME}Targets.cmake\""
        " DESTINATION \"${CMAKE_INSTALL_LIBDIR}/cmake/${_VIX_SOURCE_PACKAGE_NAME}\")\n");
    for (const auto &[name, alias] : exports)
    {
      text.append("if(TARGET " + alias + ")\nmessage(FATAL_ERROR \"Source export alias already belongs to another provider\")\nendif()\n"
          "add_library(" + alias + " ALIAS " + names.at(name) + ")\n");
      installedAliases.append("if(NOT TARGET " + alias + ")\nadd_library(" + alias + " ALIAS " + names.at(name) + ")\n"
          "else()\nget_target_property(_vix_source_alias " + alias + " ALIASED_TARGET)\n"
          "if(NOT _vix_source_alias STREQUAL " + literal(names.at(name)) + ")\n"
          "message(FATAL_ERROR \"Source export alias belongs to another provider\")\nendif()\nendif()\n");
    }
    return {std::move(text.value), std::move(config.value), std::move(installedAliases.value), std::move(languages)};
  }
}
