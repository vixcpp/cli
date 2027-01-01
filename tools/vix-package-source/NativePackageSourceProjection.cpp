#include "NativePackageSourceProjection.hpp"
#include <algorithm>
#include <set>
#include <vix/cli/project/native/ProjectLockState.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/DependencyFile.hpp>

namespace vix::cli::project::native::detail
{
  namespace n = vix::engine::native;
  namespace fs = std::filesystem;
  namespace
  {
    std::string text(const fs::path &path)
    {
      const auto bytes = path.generic_u8string();
      return {bytes.begin(), bytes.end()};
    }
    bool contained(const fs::path &relative)
    {
      return !relative.empty() && !relative.is_absolute() &&
             std::none_of(relative.begin(), relative.end(), [](const auto &part) { return part == ".."; });
    }
  } // namespace
  NativePackageSourceProjection project_native_package_sources(const n::NativeWorkspace &workspace,
                                                               const NativePackageSourceRequest &request)
  {
    NativePackageSourceProjection result;
    const auto fail = [&](std::string issue) { result.issues.push_back(std::move(issue)); };
    if (request.targets.empty() || request.targets.size() > 256 || request.externalTargets.size() > 256 ||
        request.externalCmakeTargets.size() > 256 || request.optionalExternalCmakeTargets.size() > 256 ||
        (!request.compatibilityOnly && !request.externalCmakeTargets.empty()) ||
        workspace.targets.size() > 100000)
    {
      fail("source package projection requires a bounded, nonempty target selection");
      return result;
    }
    for (const auto &name : request.optionalExternalCmakeTargets)
      if (!request.externalCmakeTargets.contains(name))
      {
        fail("optional CMake boundary has no explicit provider binding: " + name);
        return result;
      }
    const auto root = std::find_if(workspace.projects.begin(), workspace.projects.end(),
                                   [](const auto &owner) { return owner.member == "."; });
    if (root == workspace.projects.end() || !root->root.is_absolute())
    {
      fail("source package projection requires a resolved workspace root");
      return result;
    }
    // Select ordinary usage dependencies first. Availability/path references
    // have no portable export contract here: selected occurrences are rejected
    // below using the original declarations, never silently emitted without
    // their inputs. Unselected workspace tools must not require a build role.
    auto usageGraph = workspace.targets;
    for (auto &entry : usageGraph)
    {
      entry.target.pathDefinitions.clear();
      entry.target.artifactUses.clear();
      entry.resolvedArtifactTargets.clear();
    }
    auto bound = n::resolve_native_target_bindings(usageGraph);
    if (!bound.valid())
    {
      result.issues = std::move(bound.issues);
      return result;
    }
    std::map<std::string, std::size_t> indices;
    std::map<std::string, const n::ResolvedNativeTarget *> entries;
    for (const auto &entry : workspace.targets)
      entries.emplace(entry.buildName, &entry);
    for (std::size_t index = 0; index != bound.targets.size(); ++index)
      if (!indices.emplace(bound.targets[index].name, index).second)
      {
        fail("duplicate source target identity");
        return result;
      }
    std::map<std::string, const NativePackageExternalSource *> external;
    std::map<std::string, std::string> cmakeExternal;
    for (const auto &[name, binding] : request.externalTargets)
    {
      const auto id = workspace.targetIdentities.find(name);
      if (id == workspace.targetIdentities.end() || !indices.contains(id->second) || request.targets.contains(name))
      {
        fail("external package boundary names an unknown or exported source target: " + name);
        return result;
      }
      auto &target = bound.targets[indices.at(id->second)];
      if (target.kind == TargetKind::executable || target.hostTool || binding.exportName.empty())
      {
        fail("external package boundary requires a named library export: " + name);
        return result;
      }
      // The provider will resolve this target's complete package closure.
      // Engine's structural resolver owns all remaining local graph traversal.
      target.uses.clear();
      target.artifactUses.clear();
      target.pathDefinitions.clear();
      if (!external.emplace(id->second, &binding).second)
      {
        fail("duplicate external source target identity: " + name);
        return result;
      }
    }
    for (const auto &[name, alias] : request.externalCmakeTargets)
    {
      const auto id = workspace.targetIdentities.find(name);
      if (id == workspace.targetIdentities.end() && request.optionalExternalCmakeTargets.contains(name)) continue;
      if (id == workspace.targetIdentities.end() || !indices.contains(id->second) || request.targets.contains(name) ||
          external.contains(id->second) || alias.empty())
      {
        fail("external CMake boundary names an unknown, duplicate or exported source target: " + name);
        return result;
      }
      auto &target = bound.targets[indices.at(id->second)];
      if (target.kind == TargetKind::executable || target.hostTool || target.artifactRole != n::NativeBuildRole::target)
      {
        fail("external CMake boundary requires a target-role library: " + name);
        return result;
      }
      target.uses.clear();
      target.artifactUses.clear();
      target.pathDefinitions.clear();
      if (!cmakeExternal.emplace(id->second, alias).second)
      {
        fail("duplicate external CMake source target identity: " + name);
        return result;
      }
    }
    std::vector<std::string> roots;
    std::map<std::string, std::string> names;
    std::set<std::string> assigned;
    for (const auto &[source, name] : request.targets)
    {
      const auto id = workspace.targetIdentities.find(source);
      if (id == workspace.targetIdentities.end() || !indices.contains(id->second) || !assigned.insert(name).second)
      {
        fail("source package selection names an unknown target or duplicate output name: " + source);
        return result;
      }
      if (!names.emplace(id->second, name).second)
      {
        fail("duplicate exported source target identity: " + source);
        return result;
      }
      roots.push_back(id->second);
    }
    const auto closure = n::resolve_target_closure(bound.targets, roots);
    if (!closure.valid())
    {
      result.issues = closure.issues;
      return result;
    }
    for (const auto &id : closure.dependencyOrder)
      if (!external.contains(id) && !names.contains(id))
      {
        if (!assigned.insert(id).second)
        {
          fail("package target name collides with a dependency identity: " + id);
          return result;
        }
        names.emplace(id, id);
      }
    result.project.format = 2;
    result.project.name = request.name;
    std::map<std::string, std::string> requirementDigests;
    for (const auto &id : closure.dependencyOrder)
    {
      if (const auto boundary = cmakeExternal.find(id); boundary != cmakeExternal.end())
      {
        // A typed usage edge remains in the common project projection. Its
        // external definition is mandatory in the generated compatibility
        // target map. No empty-provider native manifest is published.
        n::NativeTarget target;
        target.name = names.at(id);
        target.kind = TargetKind::interface_library;
        target.defaultBuild = false;
        result.externalCmakeTargets.emplace(target.name, boundary->second);
        result.project.targets.push_back(std::move(target));
        continue;
      }
      if (const auto dependency = external.find(id); dependency != external.end())
      {
        const auto &requirement = dependency->second->requirement;
        NativeProject declaration;
        declaration.packages.push_back(requirement);
        const auto digest = project_requirements_digest(declaration);
        const auto [previous, inserted] = requirementDigests.emplace(requirement.alias, digest);
        if (!inserted && previous->second != digest)
        {
          fail("external package boundaries disagree on requirement: " + requirement.alias);
          return result;
        }
        if (inserted)
          result.project.packages.push_back(requirement);
        continue;
      }
      const auto &entry = *entries.at(id);
      auto target = bound.targets[indices.at(id)];
      if (!target.packageUses.empty() || n::native_target_is_imported(target) || target.hostTool ||
          target.artifactRole != n::NativeBuildRole::target || !entry.target.pathDefinitions.empty() ||
          !entry.target.artifactUses.empty() || !target.configuredHeaders.empty() ||
          !target.configuredSources.empty() || !target.generatedSources.empty() || !target.generatedIncludes.empty() ||
          !target.generatorUses.empty() || !target.requiresFeatures.empty() || !target.featureUses.empty())
      {
        fail("source package target requires an unsupported owner-relative export contract: " + id);
        return result;
      }
      const auto relative = entry.sourceRoot.lexically_relative(root->root);
      if (!contained(relative))
      {
        fail("source package owner is outside the resolved workspace: " + id);
        return result;
      }
      const auto prefix = vix::engine::normalize_dependency_path(fs::path{"sources"} / relative);
      result.owners.emplace(entry.sourceRoot, prefix);
      const auto relocate = [&](std::string &path)
      {
        const auto value = fs::path{std::u8string{path.begin(), path.end()}};
        if (!contained(value))
          return false;
        path = text(vix::engine::normalize_dependency_path(prefix / value));
        return true;
      };
      for (auto &source : target.sources)
        if (!relocate(source))
        {
          fail("invalid source package source path: " + id);
          return result;
        }
      for (auto &group : target.sourceGroups)
        for (auto &source : group.sources)
          if (!relocate(source))
          {
            fail("invalid conditional source package path: " + id);
            return result;
          }
      const auto relocateIncludes = [&](auto &includes)
      {
        for (auto &include : includes)
          for (auto &path : include.paths)
            if (!relocate(path))
              return false;
        return true;
      };
      if (!relocateIncludes(target.includes))
      {
        fail("invalid source package include path: " + id);
        return result;
      }
      for (auto &variant : target.platformRequirements)
        if (!relocateIncludes(variant.includes))
        {
          fail("invalid platform source package include path: " + id);
          return result;
        }
      if (!target.cxxStandard)
        target.cxxStandard = entry.projectStandard;
      if (!target.cStandard)
        target.cStandard = entry.projectCStandard;
      if (!target.outputName && target.kind != TargetKind::interface_library)
        target.outputName = entry.localName;
      target.name = names.at(id);
      target.defaultBuild =
          request.targets.end() != std::find_if(request.targets.begin(), request.targets.end(),
                                                [&](const auto &selection) { return selection.second == target.name; });
      std::vector<InternalTargetUse> local;
      for (const auto &use : target.uses)
        if (const auto dependency = external.find(use.target); dependency != external.end())
          target.packageUses.push_back(
              {use.visibility, dependency->second->requirement.alias, dependency->second->exportName});
        else
          local.push_back({use.visibility, names.at(use.target)});
      target.uses = std::move(local);
      result.project.targets.push_back(std::move(target));
    }
    const auto serialized = serialize_native_manifest(result.project);
    if (!serialized.valid())
    {
      fail(serialized.issues.empty() ? "source package manifest serialization failed"
                                     : serialized.issues.front().message);
      return result;
    }
    result.compatibilityOnly = request.compatibilityOnly;
    if (!request.compatibilityOnly) result.manifest = *serialized.text;
    return result;
  }
} // namespace vix::cli::project::native::detail
