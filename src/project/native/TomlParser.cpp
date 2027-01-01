#include <vix/cli/project/native/TomlParser.hpp>

#include <vix/engine/detail/ManifestReader.hpp>

#include <algorithm>
#include <charconv>
#include <atomic>
#include <chrono>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace vix::cli::project::native
{
  namespace
  {
    using namespace std::string_view_literals;

    using namespace vix::engine::native::detail;
    using vix::engine::native::detail::string_array;

    std::string version_text(const Version &version)
    {
      auto text = std::to_string(version.major) + "." + std::to_string(version.minor) + "." +
        std::to_string(version.patch);
      if (version.prerelease) text += "-" + *version.prerelease;
      return text;
    }

    const char *visibility_name(UsageVisibility visibility)
    {
      switch (visibility)
      {
      case UsageVisibility::private_: return "private";
      case UsageVisibility::public_: return "public";
      case UsageVisibility::interface_: return "interface";
      }
      return "private";
    }

    const char *target_kind_name(TargetKind kind)
    {
      switch (kind)
      {
      case TargetKind::executable: return "executable";
      case TargetKind::static_library: return "static";
      case TargetKind::shared_library: return "shared";
      case TargetKind::interface_library: return "interface";
      }
      return "executable";
    }

    const char *standard_name(CxxStandard standard)
    { return standard == CxxStandard::cxx20 ? "c++20" : "c++23"; }

    const char *c_standard_name(CStandard standard)
    {
      switch (standard)
      {
      case CStandard::c99: return "c99";
      case CStandard::c11: return "c11";
      case CStandard::c17: return "c17";
      }
      return "invalid";
    }

    std::string revision_name(const GitRevisionRequirement &revision)
    {
      return std::visit([](const auto &value)
      {
        using Revision = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Revision, CommitRevision>) return std::string{"commit"};
        if constexpr (std::is_same_v<Revision, TagRevision>) return std::string{"tag"};
        return std::string{"branch"};
      }, revision);
    }

    const std::string &revision_value(const GitRevisionRequirement &revision)
    { return std::visit([](const auto &value) -> const std::string & { return value.value; }, revision); }

    toml::table requirement_table(const PackageRequirement &requirement)
    {
      toml::table table;
      table.insert("alias", requirement.alias);
      std::visit([&](const auto &source)
      {
        using Source = std::decay_t<decltype(source)>;
        if constexpr (std::is_same_v<Source, RegistryRequirement>)
        {
          table.insert("source", "registry");
          table.insert("registry", source.identity.registry);
          table.insert("publisher", source.identity.publisher);
          table.insert("name", source.identity.name);
          toml::table version;
          if (const auto *exact = std::get_if<ExactVersion>(&source.version))
            version.insert("exact", version_text(exact->version));
          else
            version.insert("compatible", version_text(std::get<CompatibleVersion>(source.version).version));
          table.insert("requirement", std::move(version));
        }
        else
        {
          table.insert("source", "git");
          table.insert("repository", source.normalizedRepository);
          toml::table revision;
          revision.insert(revision_name(source.revision), revision_value(source.revision));
          table.insert("revision", std::move(revision));
        }
      }, requirement.source);
      return table;
    }

    toml::array string_array(const std::vector<std::string> &values)
    {
      toml::array result;
      for (const auto &value : values) result.push_back(value);
      return result;
    }

    template<class Requirements>
    void append_usage_table(toml::table &item, const Requirements &target)
    {
      if (!target.compileRequirements.empty())
      {
        toml::table compile;
        for (const auto &requirement : target.compileRequirements)
        {
          const auto name = visibility_name(requirement.visibility);
          if (!compile.contains(name)) compile.insert(name, toml::table{});
          auto &group = *compile.get(name)->as_table();
          const auto &options = requirement.options;
          if (options.exceptions) group.insert_or_assign("exceptions", *options.exceptions);
          if (options.rtti) group.insert_or_assign("rtti", *options.rtti);
          if (options.pic) group.insert_or_assign("pic", *options.pic);
          if (options.assertions) group.insert_or_assign("assertions", *options.assertions);
          if (options.msvcRuntime) group.insert_or_assign("msvc-runtime", std::string{vix::engine::native::to_string(*options.msvcRuntime)});
          if (options.warningsAsErrors) group.insert_or_assign("warnings-as-errors", *options.warningsAsErrors);
          if (options.warnings) group.insert_or_assign("warnings", *options.warnings == NativeWarningMode::strict ?
              "strict" : *options.warnings == NativeWarningMode::omit ? "omit" : "default");
          if (!options.gnuWarningOptions.empty() || !options.msvcWarningOptions.empty())
          {
            if (!group.contains("warning-options")) group.insert("warning-options", toml::table{});
            auto &warnings = *group.get("warning-options")->as_table();
            for (const auto &[dialect, values] : {std::pair{"gnu", &options.gnuWarningOptions}, std::pair{"msvc", &options.msvcWarningOptions}})
              if (!values->empty())
              {
                if (!warnings.contains(dialect)) warnings.insert(dialect, toml::array{});
                auto &combined = *warnings.get(dialect)->as_array();
                for (const auto &value : *values)
                  if (std::none_of(combined.begin(), combined.end(), [&](const auto &entry) { return entry.template value<std::string>() == value; }))
                    combined.push_back(value);
              }
          }
        }
        item.insert("compile", std::move(compile));
      }
      if (!target.systemRequirements.empty())
      {
        toml::table system;
        for (const auto visibility : {UsageVisibility::private_, UsageVisibility::public_, UsageVisibility::interface_})
        {
          std::vector<std::string> values;
          for (const auto &requirement : target.systemRequirements)
            if (requirement.visibility == visibility) values.emplace_back(to_string(requirement));
          if (!values.empty()) system.insert(visibility_name(visibility), string_array(values));
        }
        item.insert("system", std::move(system));
      }
      for (const bool system : {false, true})
      {
        toml::table visibility;
        for (const auto access : {UsageVisibility::private_, UsageVisibility::public_, UsageVisibility::interface_})
        {
          std::vector<std::string> paths;
          bool declared = false;
          for (const auto &include : target.includes)
            if (include.visibility == access && include.system == system)
            {
              declared = true;
              paths.insert(paths.end(), include.paths.begin(), include.paths.end());
            }
          if (declared) visibility.insert(visibility_name(access), string_array(paths));
        }
        if (!visibility.empty()) item.insert(system ? "system-includes" : "includes", std::move(visibility));
      }
      if (!target.definitions.empty())
      {
        toml::table definitions;
        for (const auto visibility : {UsageVisibility::private_, UsageVisibility::public_, UsageVisibility::interface_})
        {
          std::vector<std::string> values;
          bool declared = false;
          for (const auto &definition : target.definitions)
            if (definition.visibility == visibility)
            {
              declared = true;
              values.insert(values.end(), definition.values.begin(), definition.values.end());
            }
          if (declared) definitions.insert(visibility_name(visibility), string_array(values));
        }
        if (!definitions.empty()) item.insert("definitions", std::move(definitions));
      }
    }

    std::string native_manifest_text(const NativeProject &project)
    {
      toml::table root;
      root.insert("format", project.format);
      toml::table projectTable;
      projectTable.insert("name", project.name);
      if (project.cxxStandard) projectTable.insert("cxx-standard", standard_name(*project.cxxStandard));
      if (project.cStandard) projectTable.insert("c-standard", c_standard_name(*project.cStandard));
      if (!project.enabledFeatures.empty()) projectTable.insert("features", string_array(project.enabledFeatures));
      root.insert("project", std::move(projectTable));
      if (!project.features.empty())
      {
        toml::array features;
        for (const auto &feature : project.features)
        {
          toml::table item;
          item.insert("name", feature.name);
          if (!feature.requiresFeatures.empty()) item.insert("requires", string_array(feature.requiresFeatures));
          if (!feature.conflicts.empty()) item.insert("conflicts", string_array(feature.conflicts));
          features.push_back(std::move(item));
        }
        root.insert("features", std::move(features));
      }
      if (!project.generators.empty())
      {
        toml::array generators;
        for (const auto &generator : project.generators)
        {
          toml::table item, tool;
          item.insert("name", generator.name);
          if (!generator.executable.empty()) tool.insert("executable", generator.executable);
          else
          {
            tool.insert("host-target", generator.hostTarget);
            if (!generator.hostMember.empty()) tool.insert("member", generator.hostMember);
          }
          item.insert("tool", std::move(tool));
          item.insert("arguments", string_array(generator.arguments));
          item.insert("outputs", string_array(generator.outputs));
          toml::array inputs;
          for (const auto &input : generator.inputs)
            if (!input.path.empty()) inputs.push_back(input.path);
            else
            {
              toml::table value; value.insert("generator", input.generator); value.insert("output", input.output);
              inputs.push_back(std::move(value));
            }
          item.insert("inputs", std::move(inputs));
          if (!generator.stdoutOutput.empty()) item.insert("stdout-output", generator.stdoutOutput);
          if (!generator.dependencies.empty()) item.insert("depends-on", string_array(generator.dependencies));
          if (!generator.inheritedEnvironment.empty()) item.insert("inherit-environment", string_array(generator.inheritedEnvironment));
          toml::table environment;
          for (const auto &[name, value] : generator.environment) environment.insert(name, value);
          if (!generator.environment.empty()) item.insert("environment", std::move(environment));
          if (generator.workingDirectory != ".") item.insert("working-directory", generator.workingDirectory);
          if (generator.timeout.count() != 0) item.insert("timeout-ms", generator.timeout.count());
          if (!generator.requiresFeatures.empty()) item.insert("requires-features", string_array(generator.requiresFeatures));
          if (!generator.operatingSystems.empty() || !generator.architectures.empty())
          {
            toml::table when; std::vector<std::string> systems, architectures;
            for (const auto value : generator.operatingSystems) systems.emplace_back(vix::engine::native::to_string(value));
            for (const auto value : generator.architectures) architectures.emplace_back(vix::engine::native::to_string(value));
            if (!systems.empty()) when.insert("os", string_array(systems));
            if (!architectures.empty()) when.insert("architecture", string_array(architectures));
            item.insert("when", std::move(when));
          }
          generators.push_back(std::move(item));
        }
        root.insert("generators", std::move(generators));
      }
      if (!project.members.empty())
      {
        toml::array members;
        for (const auto &member : project.members)
        {
          toml::table item;
          item.insert("name", member.name); item.insert("path", member.path);
          if (member.features) item.insert("features", string_array(*member.features));
          if (!member.requiresFeatures.empty()) item.insert("requires-features", string_array(member.requiresFeatures));
          members.push_back(std::move(item));
        }
        toml::table workspace;
        workspace.insert("members", std::move(members));
        root.insert("workspace", std::move(workspace));
      }

      toml::array packages;
      for (const auto &package : project.packages) packages.push_back(requirement_table(package));
      if (!project.packages.empty()) root.insert("packages", std::move(packages));

      toml::array targets;
      for (const auto &target : project.targets)
      {
        toml::table item;
        item.insert("name", target.name);
        item.insert("kind", target_kind_name(target.kind));
        if (target.artifact) item.insert("artifact", *target.artifact);
        if (!target.platformArtifacts.empty())
        {
          toml::array variants;
          for (const auto &candidate : target.platformArtifacts)
          {
            toml::table value, when;
            value.insert("file", candidate.file);
            std::vector<std::string> systems, architectures;
            for (const auto system : candidate.operatingSystems) systems.emplace_back(vix::engine::native::to_string(system));
            for (const auto architecture : candidate.architectures) architectures.emplace_back(vix::engine::native::to_string(architecture));
            if (!systems.empty()) when.insert("os", string_array(systems));
            if (!architectures.empty()) when.insert("architecture", string_array(architectures));
            if (!candidate.compilerTargets.empty()) when.insert("triple", string_array(candidate.compilerTargets));
            if (candidate.minimumAndroidApi) when.insert("android-api-min", static_cast<std::int64_t>(*candidate.minimumAndroidApi));
            value.insert("when", std::move(when));
            variants.push_back(std::move(value));
          }
          item.insert("platform-artifacts", std::move(variants));
        }
        if (!target.defaultBuild) item.insert("default-build", false);
        if (!target.artifactUses.empty())
        {
          toml::array uses;
          for (const auto &use : target.artifactUses)
          {
            toml::table value, when;
            value.insert("target", use.target);
            std::vector<std::string> systems, architectures;
            for (const auto system : use.operatingSystems) systems.emplace_back(vix::engine::native::to_string(system));
            for (const auto architecture : use.architectures) architectures.emplace_back(vix::engine::native::to_string(architecture));
            if (!systems.empty()) when.insert("os", string_array(systems));
            if (!architectures.empty()) when.insert("architecture", string_array(architectures));
            if (!when.empty()) value.insert("when", std::move(when));
            uses.push_back(std::move(value));
          }
          item.insert("artifact-uses", std::move(uses));
        }
        if (!target.requiresFeatures.empty()) item.insert("requires-features", string_array(target.requiresFeatures));
        if (!target.featureUses.empty())
        {
          toml::array uses;
          for (const auto &use : target.featureUses)
          {
            toml::table value;
            value.insert("target", use.target);
            value.insert("visibility", visibility_name(use.visibility));
            if (!use.requiresFeatures.empty()) value.insert("requires-features", string_array(use.requiresFeatures));
            if (!use.excludesFeatures.empty()) value.insert("excludes-features", string_array(use.excludesFeatures));
            uses.push_back(std::move(value));
          }
          item.insert("feature-uses", std::move(uses));
        }
        if (!target.sources.empty()) item.insert("sources", string_array(target.sources));
        if (!target.sourceGroups.empty())
        {
          toml::array groups;
          for (const auto &group : target.sourceGroups)
          {
            toml::table value;
            value.insert("sources", string_array(group.sources));
            toml::table when;
            std::vector<std::string> systems, architectures;
            for (const auto system : group.operatingSystems) systems.emplace_back(vix::engine::native::to_string(system));
            for (const auto architecture : group.architectures) architectures.emplace_back(vix::engine::native::to_string(architecture));
            if (!systems.empty()) when.insert("os", string_array(systems));
            if (!architectures.empty()) when.insert("architecture", string_array(architectures));
            if (!group.compilerTargets.empty()) when.insert("triple", string_array(group.compilerTargets));
            if (group.minimumAndroidApi) when.insert("android-api-min", static_cast<std::int64_t>(*group.minimumAndroidApi));
            value.insert("when", std::move(when));
            groups.push_back(std::move(value));
          }
          item.insert("source-groups", std::move(groups));
        }
        append_usage_table(item, target);
        if (!target.platformRequirements.empty())
        {
          toml::array groups;
          for (const auto &requirements : target.platformRequirements)
          {
            toml::table value, when;
            std::vector<std::string> systems, architectures;
            for (const auto system : requirements.operatingSystems) systems.emplace_back(vix::engine::native::to_string(system));
            for (const auto architecture : requirements.architectures) architectures.emplace_back(vix::engine::native::to_string(architecture));
            if (!systems.empty()) when.insert("os", string_array(systems));
            if (!architectures.empty()) when.insert("architecture", string_array(architectures));
            if (!requirements.compilerTargets.empty()) when.insert("triple", string_array(requirements.compilerTargets));
            if (requirements.minimumAndroidApi) when.insert("android-api-min", static_cast<std::int64_t>(*requirements.minimumAndroidApi));
            value.insert("when", std::move(when));
            append_usage_table(value, requirements);
            groups.push_back(std::move(value));
          }
          item.insert("platform-requirements", std::move(groups));
        }
        if (!target.pathDefinitions.empty())
        {
          toml::array definitions;
          for (const auto &reference : target.pathDefinitions)
          {
            toml::table value; value.insert("name", reference.name);
            if (!reference.target.empty()) value.insert("target", reference.target);
            if (!reference.source.empty()) value.insert("source", reference.source);
            if (!reference.tool.empty()) value.insert("tool", reference.tool);
            value.insert("visibility", visibility_name(reference.visibility)); definitions.push_back(std::move(value));
          }
          item.insert("path-definitions", std::move(definitions));
        }
        if (target.runtime)
        {
          toml::table runtime; runtime.insert("name", target.runtime->name);
          if (target.runtime->file) runtime.insert("file", *target.runtime->file);
          toml::array system; for (const auto &name : target.runtime->system) system.push_back(name);
          runtime.insert("system", std::move(system)); item.insert("runtime", std::move(runtime));
        }
        if (target.outputName) item.insert("output-name", *target.outputName);
        if (!target.publicHeaders.empty())
        {
          toml::array headers;
          for (const auto &inventory : target.publicHeaders)
          {
            toml::table declaration;
            declaration.insert("root", inventory.root);
            declaration.insert("files", string_array(inventory.files));
            headers.push_back(std::move(declaration));
          }
          item.insert("public-headers", std::move(headers));
        }
        if (target.libraryPrefix) item.insert("library-prefix", *target.libraryPrefix);
        if (target.sharedVersion)
        {
          toml::table version; version.insert("version", target.sharedVersion->version); version.insert("abi", target.sharedVersion->abi);
          item.insert("shared-version", std::move(version));
        }
        if (target.cxxStandard) item.insert("cxx-standard", standard_name(*target.cxxStandard));
        if (target.interproceduralOptimization) item.insert("interprocedural-optimization", *target.interproceduralOptimization);
        else if (!target.interproceduralOptimizationProfiles.empty())
        {
          toml::table profiles;
          if (target.interproceduralOptimizationProfiles.debug) profiles.insert("debug", *target.interproceduralOptimizationProfiles.debug);
          if (target.interproceduralOptimizationProfiles.release) profiles.insert("release", *target.interproceduralOptimizationProfiles.release);
          item.insert("interprocedural-optimization", std::move(profiles));
        }
        if (target.hostTool) item.insert("host-tool", true);
        if (target.artifactRole == vix::engine::native::NativeBuildRole::host) item.insert("artifact-role", "host");
        if (!target.generatorUses.empty()) item.insert("generators", string_array(target.generatorUses));
        if (!target.generatedSources.empty())
        {
          toml::array sources;
          for (const auto &source : target.generatedSources)
          {
            toml::table value; value.insert("generator", source.generator); value.insert("output", source.output);
            sources.push_back(std::move(value));
          }
          item.insert("generated-sources", std::move(sources));
        }
        if (!target.generatedIncludes.empty())
        {
          toml::array includes;
          for (const auto &include : target.generatedIncludes)
          {
            toml::table value; value.insert("generator", include.generator); value.insert("path", include.path);
            value.insert("visibility", visibility_name(include.visibility)); includes.push_back(std::move(value));
          }
          item.insert("generated-includes", std::move(includes));
        }
        if (target.cStandard) item.insert("c-standard", c_standard_name(*target.cStandard));
        if (target.language) item.insert("language", *target.language == NativeLanguage::c ? "c" : "c++");
        if (!target.configuredHeaders.empty())
        {
          toml::array headers;
          for (const auto &header : target.configuredHeaders)
          {
            toml::table configured;
            configured.insert("input", header.input);
            configured.insert("output", header.output);
            configured.insert("visibility", visibility_name(header.visibility));
            toml::table values;
            for (const auto &[key, value] : header.values) values.insert(key, value);
            configured.insert("values", std::move(values));
            headers.push_back(std::move(configured));
          }
          item.insert("configured-headers", std::move(headers));
        }
        if (!target.configuredSources.empty())
        {
          toml::array sources;
          for (const auto &source : target.configuredSources)
          {
            toml::table configured;
            configured.insert("input", source.input);
            configured.insert("output", source.output);
            toml::table values;
            for (const auto &[key, value] : source.values) values.insert(key, value);
            configured.insert("values", std::move(values));
            sources.push_back(std::move(configured));
          }
          item.insert("configured-sources", std::move(sources));
        }
        if (!target.localUses.empty())
        {
          toml::array uses;
          for (const auto &use : target.localUses)
          {
            toml::table entry;
            entry.insert("member", use.member); entry.insert("target", use.target);
            entry.insert("visibility", visibility_name(use.visibility));
            if (!use.requiresFeatures.empty()) entry.insert("requires-features", string_array(use.requiresFeatures));
            uses.push_back(std::move(entry));
          }
          item.insert("local-uses", std::move(uses));
        }
        if (!target.uses.empty())
        {
          if (project.format >= 2)
          {
            toml::array uses;
            for (const auto &use : target.uses)
            {
              toml::table dependency;
              dependency.insert("target", use.target);
              dependency.insert("visibility", visibility_name(use.visibility));
              uses.push_back(std::move(dependency));
            }
            item.insert("uses", std::move(uses));
          }
          else
          {
            toml::table uses;
            for (const auto visibility : {UsageVisibility::private_, UsageVisibility::public_, UsageVisibility::interface_})
            {
              std::vector<std::string> values;
              for (const auto &use : target.uses) if (use.visibility == visibility) values.push_back(use.target);
              if (!values.empty()) uses.insert(visibility_name(visibility), string_array(values));
            }
            if (!uses.empty()) item.insert("uses", std::move(uses));
          }
        }
        toml::array packageUses;
        for (const auto &use : target.packageUses)
        {
          toml::table packageUse;
          packageUse.insert("package", use.requirementAlias);
          packageUse.insert("target", use.exportName);
          packageUse.insert("visibility", visibility_name(use.visibility));
          packageUses.push_back(std::move(packageUse));
        }
        if (!target.packageUses.empty()) item.insert("package-uses", std::move(packageUses));
        if (!target.sdkRequirements.empty())
        {
          toml::table sdk;
          for (const auto visibility : {UsageVisibility::private_, UsageVisibility::public_})
          {
            std::vector<std::string> components;
            for (const auto &requirement : target.sdkRequirements)
              if (requirement.visibility == visibility)
                components.push_back(requirement.component);
            if (!components.empty())
              sdk.insert(visibility_name(visibility), string_array(components));
          }
          item.insert("sdk", std::move(sdk));
        }
        targets.push_back(std::move(item));
      }
      root.insert("targets", std::move(targets));

      toml::array tests;
      for (const auto &test : project.tests)
      {
        toml::table item;
        item.insert("name", test.name);
        if (test.command.empty()) item.insert("target", test.target);
        else item.insert("command", string_array(test.command));
        if (test.kind == NativeTestKind::compile_fail) item.insert("kind", "compile-fail");
        if (test.kind == NativeTestKind::compile_pass) item.insert("kind", "compile-pass");
        if (!test.expectedDiagnostic.empty()) item.insert("expected-diagnostic", test.expectedDiagnostic);
        if (test.timeout) item.insert("timeout-ms", static_cast<std::int64_t>(test.timeout->count()));
        if (test.expectedExitCode != 0) item.insert("expected-exit-code", test.expectedExitCode);
        if (test.skipExitCode) item.insert("skip-exit-code", *test.skipExitCode);
        if (test.runSerial) item.insert("run-serial", true);
        if (!test.operatingSystems.empty() || !test.architectures.empty())
        {
          toml::table when;
          std::vector<std::string> systems, architectures;
          for (const auto system : test.operatingSystems) systems.emplace_back(vix::engine::native::to_string(system));
          for (const auto architecture : test.architectures) architectures.emplace_back(vix::engine::native::to_string(architecture));
          if (!systems.empty()) when.insert("os", string_array(systems));
          if (!architectures.empty()) when.insert("architecture", string_array(architectures));
          item.insert("when", std::move(when));
        }
        if (!test.arguments.empty()) item.insert("arguments", string_array(test.arguments));
        if (!test.artifactArguments.empty())
        {
          toml::array references;
          for (const auto &reference : test.artifactArguments)
          {
            toml::table value; value.insert("position", static_cast<std::int64_t>(reference.position));
            value.insert("target", reference.target); references.push_back(std::move(value));
          }
          item.insert("artifact-arguments", std::move(references));
        }
        if (!test.runner.empty()) item.insert("runner", string_array(test.runner));
        if (!test.environment.empty())
        {
          toml::table environment;
          for (const auto &[name, value] : test.environment) environment.insert(name, value);
          item.insert("environment", std::move(environment));
        }
        tests.push_back(std::move(item));
      }
      if (!project.tests.empty()) root.insert("tests", std::move(tests));
      std::ostringstream output;
      // TOML trims an initial newline in multiline strings. Keep literal
      // argument and environment bytes by using escaped single-line strings.
      output << toml::toml_formatter{root, toml::toml_formatter::default_flags &
          ~toml::format_flags::allow_multi_line_strings};
      std::string text = output.str();
      if (text.empty() || text.back() != '\n') text.push_back('\n');
      return text;
    }

    NativeProjectMutationResult mutation_failure(NativeProjectMutationErrorCode code,
      std::string subject, std::string message)
    { return {{{code, std::move(subject), std::move(message)}}}; }

    bool valid_project_candidate(const NativeProject &project)
    { return validate_native_project(project).valid(); }

    std::string package_export_name(const Table &table, const std::string &path)
    {
      const auto &node = required(table, "name", path);
      auto name = string_value(node, path + ".name");
      if (!valid_package_alias(name))
      {
        std::string displayed;
        for (std::size_t i = 0; i < std::min<std::size_t>(name.size(), 80); ++i)
        {
          const auto character = static_cast<unsigned char>(name[i]);
          displayed.push_back(character >= 0x20 && character < 0x7f ? static_cast<char>(character) : '?');
        }
        if (name.size() > 80) displayed += "...";
        fail(ParseErrorCode::invalid_value, path + ".name",
          "invalid package export identifier '" + displayed +
          "': expected lowercase ASCII letters or digits separated by single hyphens", &node);
      }
      return name;
    }

    PackageContract package_contract(const Table &root)
    {
      strict_keys(root, {"format", "package", "packages", "integration", "exports"}, "");
      PackageContract contract;
      contract.format = format_value(root);
      const auto &identityNode = required(root, "package", "");
      const auto &identity = as_table(identityNode, "package");
      const auto sourceNode = &required(identity, "source", "package");
      const auto source = string_value(*sourceNode, "package.source");
      if (source == "registry")
      {
        strict_keys(identity, {"source", "registry", "publisher", "name", "version", "description", "license", "repository", "homepage", "keywords"}, "package");
        RegistryPackageIdentity packageIdentity{required_string(identity, "registry", "package"),
                                                required_string(identity, "publisher", "package"), required_string(identity, "name", "package")};
        const auto &versionNode = required(identity, "version", "package");
        contract.identity = RegistryPackageContractIdentity{std::move(packageIdentity), version_value(versionNode, "package.version")};
        contract.metadata.description = optional_string(identity, "description", "package");
        contract.metadata.license = optional_string(identity, "license", "package");
        contract.metadata.repository = optional_string(identity, "repository", "package");
        contract.metadata.homepage = optional_string(identity, "homepage", "package");
        if (const auto *keywords = identity.get("keywords"))
          contract.metadata.keywords = string_array(*keywords, "package.keywords");
      }
      else if (source == "git")
      {
        strict_keys(identity, {"source"}, "package");
        contract.identity = GitPackageContractIdentity{};
      }
      else
        fail(ParseErrorCode::invalid_value, "package.source", "source must be registry or git", sourceNode);

      contract.packages = requirements(root, "");
      const auto &integrationNode = required(root, "integration", "");
      const auto &integration = as_table(integrationNode, "integration");
      const auto typeNode = &required(integration, "type", "integration");
      const auto type = string_value(*typeNode, "integration.type");
      if (type == "native-vix")
      {
        strict_keys(integration, {"type", "include-roots"}, "integration");
        const auto &rootsNode = required(integration, "include-roots", "integration");
        contract.integration = NativeVixIntegration{string_array(rootsNode, "integration.include-roots")};
        contract.exports = table_array<PackageExport>(root, "exports", "", true,
                                                      [](const Table &table, const std::string &path)
                                                      {
                                                        strict_keys(table, {"name", "project-target"}, path);
                                                        return PackageExport{package_export_name(table, path), NativeExportMapping{required_string(table, "project-target", path)}};
                                                      });
      }
      else if (type == "cmake-config")
      {
        strict_keys(integration, {"type", "config-name"}, "integration");
        const auto configName = required_string(integration, "config-name", "integration");
        contract.integration = CMakeConfigIntegration{configName};
        contract.exports = table_array<PackageExport>(root, "exports", "", true,
                                                      [](const Table &table, const std::string &path)
                                                      {
                                                        strict_keys(table, {"name", "cmake-target"}, path);
                                                        return PackageExport{package_export_name(table, path), CMakeExportMapping{required_string(table, "cmake-target", path)}};
                                                      });
      }
      else
        fail(ParseErrorCode::invalid_value, "integration.type", "type must be native-vix or cmake-config", typeNode);
      return contract;
    }

    std::variant<NormalizedDeclaredRegistry, NormalizedDeclaredGit> declared_value(const Node &node, const std::string &path)
    {
      const auto &table = as_table(node, path);
      const auto sourceNode = &required(table, "source", path);
      const auto source = string_value(*sourceNode, path + ".source");
      if (source == "registry")
      {
        strict_keys(table, {"source", "registry", "publisher", "name", "exact", "compatible"}, path);
        RegistryPackageIdentity identity{required_string(table, "registry", path), required_string(table, "publisher", path), required_string(table, "name", path)};
        const auto mode = mode_key(table, {"exact", "compatible"}, path, node);
        auto version = version_value(required(table, mode, path), path + "." + mode);
        if (mode == "exact")
          return NormalizedDeclaredRegistry{std::move(identity), ExactVersion{std::move(version)}};
        return NormalizedDeclaredRegistry{std::move(identity), CompatibleVersion{std::move(version)}};
      }
      if (source == "git")
      {
        strict_keys(table, {"source", "repository", "commit", "tag", "branch"}, path);
        // As above, schema extraction does not normalize source locators.
        auto repository = required_string(table, "repository", path);
        const auto mode = mode_key(table, {"commit", "tag", "branch"}, path, node);
        auto value = required_string(table, mode, path);
        auto revision = parse_revision(mode, std::move(value));
        return NormalizedDeclaredGit{std::move(repository), true, std::move(revision)};
      }
      fail(ParseErrorCode::invalid_value, path + ".source", "source must be registry or git", sourceNode);
    }

    std::vector<LockDependency> dependencies(const Table &table, const std::string &path)
    {
      const auto *node = table.get("dependencies");
      if (!node)
        return {};
      const auto *array = node->as_array();
      if (!array || !array->is_array_of_tables())
        fail(ParseErrorCode::invalid_discriminated_shape, path + ".dependencies", "dependencies must be omitted when empty and otherwise use nested array-of-tables", node);
      std::vector<LockDependency> result;
      std::size_t index = 0;
      for (const auto &entry : *array)
      {
        const auto itemPath = path + ".dependencies[" + std::to_string(index++) + "]";
        const auto &dependency = as_table(entry, itemPath);
        strict_keys(dependency, {"alias", "node"}, itemPath);
        result.push_back({required_string(dependency, "alias", itemPath), required_string(dependency, "node", itemPath)});
      }
      return result;
    }

    Lockfile lockfile(const Table &root)
    {
      strict_keys(root, {"format", "root-requirements-digest", "roots", "nodes"}, "");
      Lockfile lock;
      lock.format = format_value(root);
      lock.roots = table_array<LockRoot>(root, "roots", "", true,
                                         [](const Table &table, const std::string &path)
                                         {
                                           strict_keys(table, {"alias", "declared", "node"}, path);
                                           const auto &declared = required(table, "declared", path);
                                           return LockRoot{required_string(table, "alias", path), declared_value(declared, path + ".declared"), required_string(table, "node", path)};
                                         });
      lock.nodes = table_array<LockNode>(root, "nodes", "", true,
                                         [](const Table &table, const std::string &path) -> LockNode
                                         {
                                           const auto sourceNode = &required(table, "source", path);
                                           const auto source = string_value(*sourceNode, path + ".source");
                                           if (source == "registry")
                                           {
                                             strict_keys(table, {"id", "source", "registry", "publisher", "name", "version", "digest", "dependencies"}, path);
                                             RegistryLockNode node;
                                             node.id = required_string(table, "id", path);
                                             node.identity = {required_string(table, "registry", path), required_string(table, "publisher", path), required_string(table, "name", path)};
                                             node.version = version_value(required(table, "version", path), path + ".version");
                                             node.contentDigest = required_string(table, "digest", path);
                                             node.dependencies = dependencies(table, path);
                                             return node;
                                           }
                                           if (source == "git")
                                           {
                                             strict_keys(table, {"id", "source", "repository", "commit", "digest", "dependencies"}, path);
                                             GitLockNode node;
                                             node.id = required_string(table, "id", path);
                                             node.normalizedRepository = required_string(table, "repository", path);
                                             node.commit = required_string(table, "commit", path);
                                             node.contentDigest = required_string(table, "digest", path);
                                             node.dependencies = dependencies(table, path);
                                             return node;
                                           }
                                           fail(ParseErrorCode::invalid_value, path + ".source", "source must be registry or git", sourceNode);
                                         });
      // Validate nested tables before reporting absent document metadata. This
      // preserves precise diagnostics when root metadata was accidentally
      // placed inside an array-of-tables entry.
      lock.rootRequirementsDigest = required_string(root, "root-requirements-digest", "");
      return lock;
    }

  } // namespace

  ParseResult<NativeProject> parse_native_manifest_text(std::string_view text, std::string_view source)
  {
    auto parsed = vix::engine::native::parse_native_manifest_text(text, source);
    if (!parsed.value) return {std::nullopt, std::move(parsed.issues)};
    return {NativeProject{std::move(*parsed.value)}, std::move(parsed.issues)};
  }
  ParseResult<NativeProject> parse_native_manifest_file(const std::filesystem::path &path)
  {
    auto parsed = vix::engine::native::parse_native_manifest_file(path);
    if (!parsed.value) return {std::nullopt, std::move(parsed.issues)};
    return {NativeProject{std::move(*parsed.value)}, std::move(parsed.issues)};
  }

  ParseResult<VersionRequirement> parse_version_requirement_constraint(
    std::string_view constraint, std::string_view source)
  {
    try
    {
      const auto separator = constraint.find('=');
      if (separator == std::string_view::npos)
        fail(ParseErrorCode::invalid_discriminated_shape, "requirement",
          "expected exact=<version> or compatible=<version>");
      const auto mode = constraint.substr(0, separator);
      const auto versionText = constraint.substr(separator + 1);
      if ((mode != "exact" && mode != "compatible") || versionText.empty() ||
          !std::all_of(versionText.begin(), versionText.end(), [](unsigned char value)
            { return (value >= '0' && value <= '9') || (value >= 'A' && value <= 'Z') ||
                (value >= 'a' && value <= 'z') || value == '.' || value == '-'; }))
        fail(ParseErrorCode::invalid_value, "requirement",
          "expected exact=<version> or compatible=<version> using a format-1 version");

      auto parsed = toml::parse("value = \"" + std::string{versionText} + "\"", source);
      const auto &node = required(parsed, "value", "");
      const auto version = version_value(node, "requirement." + std::string{mode});
      if (!valid_semver(version))
        fail(ParseErrorCode::invalid_value, "requirement", "invalid format-1 semantic version");
      if (mode == "exact")
        return {VersionRequirement{ExactVersion{version}}, {}};
      return {VersionRequirement{CompatibleVersion{version}}, {}};
    }
    catch (const Failure &failure)
    {
      return {std::nullopt, {failure.issue}};
    }
    catch (const toml::parse_error &error)
    {
      return {std::nullopt, {issue(ParseErrorCode::toml_syntax_error, "requirement",
        std::string{error.description()}, &error.source())}};
    }
    catch (const std::exception &error)
    {
      return {std::nullopt, {issue(ParseErrorCode::invalid_value, "requirement", error.what())}};
    }
  }

  NativeManifestSerializationResult serialize_native_manifest(const NativeProject &project)
  {
    NativeManifestSerializationResult result;
    const auto validation = validate_native_project(project);
    if (!validation.valid())
    {
      result.issues = validation.issues;
      return result;
    }
    try
    {
      result.text = native_manifest_text(project);
    }
    catch (const std::exception &error)
    {
      result.issues.push_back({ValidationCode::invalid_project_name, "", error.what(), std::nullopt});
    }
    return result;
  }

  NativeProjectMutationResult add_root_package_requirement(NativeProject &project, PackageRequirement requirement)
  {
    if (!valid_project_candidate(project))
      return mutation_failure(NativeProjectMutationErrorCode::invalid_project, "vix.toml",
        "cannot mutate an invalid native project model");
    if (std::any_of(project.packages.begin(), project.packages.end(), [&](const auto &existing)
      { return existing.alias == requirement.alias; }))
      return mutation_failure(NativeProjectMutationErrorCode::duplicate_requirement_alias, requirement.alias,
        "a root package requirement already uses this alias");
    auto candidate = project;
    candidate.packages.push_back(std::move(requirement));
    const auto validation = validate_native_project(candidate);
    if (!validation.valid())
      return mutation_failure(NativeProjectMutationErrorCode::invalid_project, "packages",
        validation.issues.front().message);
    project = std::move(candidate);
    return {};
  }

  NativeProjectMutationResult remove_root_package_requirement(NativeProject &project, std::string_view alias)
  {
    if (!valid_project_candidate(project))
      return mutation_failure(NativeProjectMutationErrorCode::invalid_project, "vix.toml",
        "cannot mutate an invalid native project model");
    const auto found = std::find_if(project.packages.begin(), project.packages.end(),
      [&](const auto &requirement) { return requirement.alias == alias; });
    if (found == project.packages.end())
      return mutation_failure(NativeProjectMutationErrorCode::requirement_not_found, std::string{alias},
        "root package requirement does not exist");
    auto candidate = project;
    candidate.packages.erase(candidate.packages.begin() + std::distance(project.packages.begin(), found));
    const auto validation = validate_native_project(candidate);
    if (!validation.valid())
      return mutation_failure(NativeProjectMutationErrorCode::invalid_project, "packages",
        validation.issues.front().message);
    project = std::move(candidate);
    return {};
  }

  NativeProjectMutationResult replace_root_package_requirement(
    NativeProject &project, std::string_view alias, PackageRequirement replacement)
  {
    if (!valid_project_candidate(project))
      return mutation_failure(NativeProjectMutationErrorCode::invalid_project, "vix.toml",
        "cannot mutate an invalid native project model");
    const auto found = std::find_if(project.packages.begin(), project.packages.end(),
      [&](const auto &requirement) { return requirement.alias == alias; });
    if (found == project.packages.end())
      return mutation_failure(NativeProjectMutationErrorCode::requirement_not_found, std::string{alias},
        "root package requirement does not exist");
    auto candidate = project;
    const auto index = static_cast<std::size_t>(std::distance(project.packages.begin(), found));
    candidate.packages[index] = std::move(replacement);
    const auto validation = validate_native_project(candidate);
    if (!validation.valid())
      return mutation_failure(NativeProjectMutationErrorCode::invalid_project, "packages",
        validation.issues.front().message);
    project = std::move(candidate);
    return {};
  }

  NativeManifestWriteResult write_native_manifest_atomic(
    const std::filesystem::path &path, const NativeProject &project)
  {
    const auto serialized = serialize_native_manifest(project);
    if (!serialized.valid() || !serialized.text)
      return {false, serialized.issues.empty() ? "native manifest serialization failed" :
        "native manifest is invalid: " + serialized.issues.front().message};

    namespace fs = std::filesystem;
    static std::atomic<std::uint64_t> sequence{0};
    const auto suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
      "-" + std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));
    const fs::path temporary = path.parent_path() /
      (path.filename().string() + ".vix-tmp-" + suffix);
    {
      std::ofstream output(temporary, std::ios::binary | std::ios::out | std::ios::trunc);
      if (!output || !(output << *serialized.text) || !(output.flush()))
      {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        return {false, "cannot write temporary native manifest"};
      }
    }
#ifdef _WIN32
    const HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE || !FlushFileBuffers(file))
    {
      if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
      std::error_code ignored;
      fs::remove(temporary, ignored);
      return {false, "cannot flush temporary native manifest"};
    }
    CloseHandle(file);
    if (!MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
      std::error_code ignored;
      fs::remove(temporary, ignored);
      return {false, "cannot atomically replace native manifest"};
    }
#else
    const int descriptor = ::open(temporary.c_str(), O_RDONLY);
    if (descriptor < 0 || ::fsync(descriptor) != 0)
    {
      if (descriptor >= 0) ::close(descriptor);
      std::error_code ignored;
      fs::remove(temporary, ignored);
      return {false, "cannot flush temporary native manifest"};
    }
    ::close(descriptor);
    std::error_code error;
    fs::rename(temporary, path, error);
    if (error)
    {
      const auto renameMessage = error.message();
      fs::remove(temporary, error);
      return {false, "cannot atomically replace native manifest: " + renameMessage};
    }
    const int directory = ::open(path.parent_path().empty() ? "." : path.parent_path().c_str(), O_RDONLY);
    if (directory >= 0) { (void)::fsync(directory); ::close(directory); }
#endif
    return {true, {}};
  }

  ParseResult<PackageContract> parse_package_contract_text(std::string_view text, std::string_view source)
  {
    return parse_text<PackageContract>(text, source, package_contract);
  }
  ParseResult<PackageContract> parse_package_contract_file(const std::filesystem::path &path)
  {
    return parse_file<PackageContract>(path, parse_package_contract_text);
  }

  PackageContractSerializationResult serialize_package_contract_text(const PackageContract &contract)
  {
    PackageContractSerializationResult result;
    const auto validation = validate_package_contract(contract);
    if (!validation.valid())
    {
      result.issues = validation.issues;
      return result;
    }
    try
    {
      toml::table root;
      root.insert("format", contract.format);
      toml::table package;
      if (const auto *registry = std::get_if<RegistryPackageContractIdentity>(&contract.identity))
      {
        package.insert("source", "registry");
        package.insert("registry", registry->identity.registry);
        package.insert("publisher", registry->identity.publisher);
        package.insert("name", registry->identity.name);
        package.insert("version", version_text(registry->version));
        if (contract.metadata.description) package.insert("description", *contract.metadata.description);
        if (contract.metadata.license) package.insert("license", *contract.metadata.license);
        if (contract.metadata.repository) package.insert("repository", *contract.metadata.repository);
        if (contract.metadata.homepage) package.insert("homepage", *contract.metadata.homepage);
        if (!contract.metadata.keywords.empty()) package.insert("keywords", string_array(contract.metadata.keywords));
      }
      else
        package.insert("source", "git");
      root.insert("package", std::move(package));
      toml::array packages;
      for (const auto &requirement : contract.packages)
        packages.push_back(requirement_table(requirement));
      root.insert("packages", std::move(packages));
      toml::table integration;
      if (const auto *native = std::get_if<NativeVixIntegration>(&contract.integration))
      {
        integration.insert("type", "native-vix");
        integration.insert("include-roots", string_array(native->includeRoots));
      }
      else
      {
        integration.insert("type", "cmake-config");
        integration.insert("config-name", std::get<CMakeConfigIntegration>(contract.integration).configName);
      }
      root.insert("integration", std::move(integration));
      toml::array exports;
      for (const auto &entry : contract.exports)
      {
        toml::table item;
        item.insert("name", entry.name);
        if (const auto *native = std::get_if<NativeExportMapping>(&entry.mapping))
          item.insert("project-target", native->projectTarget);
        else
          item.insert("cmake-target", std::get<CMakeExportMapping>(entry.mapping).cmakeTarget);
        exports.push_back(std::move(item));
      }
      root.insert("exports", std::move(exports));
      std::ostringstream output;
      output << root;
      result.text = output.str();
    }
    catch (const std::exception &error)
    {
      result.issues.push_back({ValidationCode::invalid_package_contract, "", error.what(), std::nullopt});
    }
    return result;
  }

  ParseResult<Lockfile> parse_lockfile_text(std::string_view text, std::string_view source)
  {
    return parse_text<Lockfile>(text, source, lockfile);
  }
  ParseResult<Lockfile> parse_lockfile_file(const std::filesystem::path &path)
  {
    return parse_file<Lockfile>(path, parse_lockfile_text);
  }
} // namespace vix::cli::project::native
