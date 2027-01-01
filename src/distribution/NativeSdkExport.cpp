#include <vix/cli/distribution/NativeSdkExport.hpp>
#include "NativeSdkCompatibility.hpp"
#include <vix/cli/project/native/SdkComponentContract.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/engine/NativeBuild.hpp>
#include <vix/engine/NativePublicHeaders.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/ContentHash.hpp>
#include <algorithm>
#include <set>
#include <stdexcept>

namespace vix::cli::distribution
{
  namespace n = vix::engine::native;
  namespace fs = std::filesystem;
  namespace
  {
    [[noreturn]] void reject(std::string message)
    { throw std::runtime_error("native SDK export: " + std::move(message)); }

    std::string folded(std::string value)
    {
      for (auto &character : value)
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
      return value;
    }
  }

  Result<NativeSdkExport> project_native_sdk_export(const n::NativeWorkspace &workspace,
      const vix::engine::NativeBuildResult &built, const std::map<std::string, std::string> &components,
      const std::map<std::string, std::string> &compatibilityTargets)
  try
  {
    if (!built.success() || built.verifiedInputSnapshots.empty())
      reject("a successful native publication with retained input snapshots is required");
    if (built.plan.role != n::NativeBuildRole::target || built.context.diagnosticMode != vix::engine::SanitizerMode::None)
      reject("SDK export requires target-role libraries without sanitizer instrumentation");
    if (components.empty() || components.size() > vix::cli::project::native::sdkComponentContracts.size() ||
        workspace.targets.size() > 100000)
      reject("component or workspace target inventory exceeds its budget");
    std::string issue;
    const auto revalidate = [&] {
      for (const auto &snapshot : built.verifiedInputSnapshots)
        if (!n::native_input_snapshot_matches(snapshot, issue)) reject("successful build inputs changed: " + issue);
    };
    revalidate();
    for (const auto &input : workspace.configurationInputs)
      if (std::none_of(built.plan.configurationInputs.begin(), built.plan.configurationInputs.end(),
          [&](const auto &actual) { return actual.path == input.path && actual.sha256 == input.sha256 &&
              actual.expectAbsent == input.expectAbsent && actual.sourceRootAtLoad == input.sourceRootAtLoad; }))
        reject("workspace manifest observations do not match the successful native build");
    // A single-project Engine plan retains source-level target names. Workspace
    // plans expose their scoped producer names through targetNames instead.
    // Adapt those identity domains only when the observed owner is the same
    // single source root; manifest/source-root evidence above is mandatory.
    const bool localPlan = workspace.projects.size() == 1 && built.plan.targetNames.empty() &&
        workspace.projects.front().root == built.plan.projectRoot;
    auto bindings = n::resolve_native_target_bindings(workspace.targets);
    if (!bindings.valid()) reject(bindings.issues.front());
    const auto platform = n::native_source_platform_from_compiler_target(built.context.toolchain.compilerTarget);
    if (!platform.operatingSystem || !platform.architecture) reject("observed compiler target is incomplete");
    std::map<std::string, const n::ResolvedNativeTarget *> owners;
    std::map<fs::path, std::string> sourceOwners;
    for (const auto &project : workspace.projects) sourceOwners.try_emplace(project.root, project.member);
    for (const auto &entry : workspace.targets) owners.emplace(entry.buildName, &entry);
    for (auto &target : bindings.targets)
    {
      const auto owner = owners.at(target.name);
      auto selected = n::select_native_requirements(target, platform, owner->projectFormat);
      if (!selected.valid()) reject(selected.issues.front());
      target = std::move(*selected.target);
    }
    std::vector<std::string> roots;
    for (const auto &[component, requested] : components)
    {
      if (!vix::cli::project::native::find_sdk_component(component))
        reject("component is not part of the official Vix SDK catalog");
      const auto found = workspace.targetIdentities.find(requested);
      if (found == workspace.targetIdentities.end()) reject("component names an unknown workspace target: " + requested);
      roots.push_back(found->second);
    }
    const auto closure = n::resolve_target_closure(bindings.targets, roots, false);
    if (!closure.valid()) reject(closure.issues.front());
    if (closure.selected.size() > 4096) reject("selected SDK closure exceeds its 4096-target budget");
    if (compatibilityTargets.size() > 128) reject("compatibility target inventory exceeds its budget");
    for (const auto &[alias, requested] : compatibilityTargets)
    {
      const auto found = workspace.targetIdentities.find(requested);
      if (!detail::valid_sdk_compatibility_name(alias))
        reject("compatibility target requires a bounded qualified external name");
      if (found == workspace.targetIdentities.end() || !closure.selected.contains(found->second))
        reject("compatibility target is outside the selected SDK closure: " + requested);
      roots.push_back(found->second);
    }
    auto publicBindings = bindings.targets;
    for (auto &target : publicBindings)
      std::erase_if(target.uses, [](const auto &use) { return use.visibility == n::UsageVisibility::private_; });
    const auto publicClosure = n::resolve_target_closure(publicBindings, roots, false);
    if (!publicClosure.valid()) reject(publicClosure.issues.front());
    std::map<std::string, std::string> names;
    for (const auto &name : closure.selected) names.emplace(name, "sdk-" + vix::engine::sha256_hex(name));
    std::map<std::string, const n::NativePlannedArtifact *> artifacts;
    for (const auto &artifact : built.plan.artifacts)
      if (!artifacts.emplace(artifact.target, &artifact).second) reject("successful build contains duplicate artifact identities");
    NativeSdkExport result;
    result.project.format = 2; result.project.name = "vix-sdk";
    result.toolchain = built.context.toolchain;
    result.buildConfiguration = built.context.configuration;
    struct SharedImage { std::filesystem::path source; std::string name; };
    std::map<std::string, SharedImage> sharedImages;
    for (const auto &[component, requested] : components)
      result.components.emplace(component, names.at(workspace.targetIdentities.at(requested)));
    for (const auto &[alias, requested] : compatibilityTargets)
      result.compatibilityTargets.emplace(alias, names.at(workspace.targetIdentities.at(requested)));
    vix::engine::InputFingerprintSession fingerprints;
    std::map<std::string, std::size_t> destinations;
    std::set<std::string> directories;
    std::uintmax_t payloadBytes = 0;
    std::size_t nameBytes = 0;
    const auto file = [&](const fs::path &source, const std::string &destination, bool machine) {
      if (destination.size() > 4096 || n::detail::portable_output_path_issue(destination))
        reject("file destination must be a bounded portable relative path");
      const auto key = folded(destination);
      const auto previous = destinations.find(key);
      if (previous != destinations.end())
      {
        const auto &retained = result.files[previous->second];
        if (retained.source != source || retained.destination != destination)
          reject("different sources or case spellings collide at SDK destination " + destination);
        if (machine) result.artifactDigests.emplace(destination, retained.sha256);
        return;
      }
      auto parent = util::native_path_from_text(key).parent_path();
      if (directories.contains(key)) reject("file collides with an SDK directory: " + destination);
      while (!parent.empty())
      {
        const auto text = util::native_path_text(parent);
        if (destinations.contains(text)) reject("SDK output contains a file/directory collision: " + destination);
        directories.insert(text); parent = parent.parent_path();
      }
      if (result.files.size() >= 100000 || destination.size() > 16u * 1024u * 1024u - nameBytes)
        reject("file inventory exceeds its entry or path-byte budget");
      std::error_code error;
      const auto size = fs::file_size(source, error);
      if (error || size > 256u * 1024u * 1024u || size > 512u * 1024u * 1024u - payloadBytes)
        reject("explicit SDK file is unavailable or exceeds the payload budget");
      const auto before = fingerprints.file_observation_identity(source);
      const auto sha = fingerprints.sha256_file_identity_bounded(source, size);
      const auto after = fingerprints.file_observation_identity(source);
      if (!before || !sha || before != after) reject("explicit SDK file changed while being observed");
      nameBytes += destination.size(); payloadBytes += size;
      destinations.emplace(key, result.files.size());
      result.files.push_back({source, destination, *sha});
      if (machine) result.artifactDigests.emplace(destination, *sha);
    };
    for (const auto &declared : bindings.targets)
    {
      if (!closure.selected.contains(declared.name)) continue;
      const auto &owner = *owners.at(declared.name);
      const auto &producerName = localPlan ? owner.localName : declared.name;
      if (declared.hostTool || declared.artifactRole != n::NativeBuildRole::target ||
          declared.kind == n::TargetKind::executable || !declared.sdkRequirements.empty())
        reject("SDK closure requires independent target-role libraries without another SDK");
      const bool publicTarget = publicClosure.selected.contains(declared.name);
      const bool compiled = declared.kind != n::TargetKind::interface_library && !n::native_target_is_imported(declared);
      if (compiled && built.plan.minimumCxxStandards.contains(producerName) && result.toolchain.cxxStandardLibrary == "libstdc++")
      {
        const auto abi = built.plan.libstdcxxAbiRequirements.find(producerName);
        if (abi == built.plan.libstdcxxAbiRequirements.end() || (abi->second != "0" && abi->second != "1"))
          reject("compiled SDK library lacks a known retained libstdc++ ABI setting");
        if (result.effectiveLibstdcxxAbi && *result.effectiveLibstdcxxAbi != abi->second)
          reject("compiled SDK closure contains incompatible libstdc++ ABI settings");
        result.effectiveLibstdcxxAbi = abi->second;
      }
      n::NativeTarget target;
      target.name = names.at(declared.name); target.kind = declared.kind; target.defaultBuild = false;
      target.language = declared.language;
      if (declared.kind != n::TargetKind::interface_library && !n::native_target_is_imported(declared))
        target.language = built.plan.minimumCxxStandards.contains(producerName) ? n::NativeLanguage::cxx : n::NativeLanguage::c;
      target.cxxStandard = declared.cxxStandard ? declared.cxxStandard : owner.projectStandard;
      target.cStandard = declared.cStandard ? declared.cStandard : owner.projectCStandard;
      target.systemRequirements = declared.systemRequirements;
      if (n::native_interprocedural_optimization(declared, built.context.configuration).value_or(false))
        reject("selected LTO library requirements cannot be represented by the current imported SDK contract");
      for (const auto &use : declared.uses)
        target.uses.push_back({use.visibility, names.at(use.target)});
      if (publicTarget)
      {
        const auto headers = n::project_native_public_headers(declared, owner.sourceRoot, owner.projectFormat);
        if (!headers.valid()) reject(headers.issues.front().message);
        std::map<std::string, const n::NativePublicHeaderFile *> headerFiles;
        for (const auto &header : headers.files) headerFiles.emplace(header.includePath, &header);
        std::map<std::string, std::string> includeRoots;
        for (const auto &inventory : declared.publicHeaders)
        {
          const auto source = util::native_path_from_text(inventory.root).lexically_normal();
          const bool systemRoot = std::any_of(declared.includes.begin(), declared.includes.end(), [&](const auto &group) {
            return group.visibility != n::UsageVisibility::private_ && group.system &&
                std::any_of(group.paths.begin(), group.paths.end(), [&](const auto &path) {
                  return util::native_path_from_text(path).lexically_normal() == source;
                });
          });
          // Keep a system provider's lookup root distinct from the ordinary
          // SDK headers. Flattening both to include/ changes warning policy.
          const auto sourceOwner = sourceOwners.find(owner.sourceRoot);
          if (sourceOwner == sourceOwners.end()) reject("header inventory lacks its workspace source owner");
          const auto destination = systemRoot ? "include/system/" +
              vix::engine::sha256_hex(sourceOwner->second + ':' + inventory.root) : "include";
          includeRoots.emplace(inventory.root, destination);
          for (const auto &name : inventory.files)
          {
            const auto key = folded(name);
            if (key.starts_with("vix/engine/") || key.starts_with("vix/diagnostics/"))
              reject("independent Engine or Diagnostics APIs cannot enter the official SDK");
            file(headerFiles.at(name)->source, destination + '/' + name, false);
          }
          target.publicHeaders.push_back({destination, inventory.files});
        }
        for (const auto &group : declared.includes)
        {
          if (group.visibility == n::UsageVisibility::private_) continue;
          auto projected = group; projected.paths.clear();
          for (const auto &path : group.paths)
          {
            const auto include = (owner.sourceRoot / util::native_path_from_text(path)).lexically_normal();
            bool mapped = false;
            for (const auto &inventory : declared.publicHeaders)
            {
              const auto source = (owner.sourceRoot / util::native_path_from_text(inventory.root)).lexically_normal();
              const auto relative = include.lexically_relative(source);
              if (relative.empty() || *relative.begin() == "..") continue;
              const auto &destination = includeRoots.at(inventory.root);
              projected.paths.push_back(relative == "." ? destination : destination + '/' + util::native_path_text(relative));
              mapped = true; break;
            }
            if (!mapped) reject("public include has no matching explicit header inventory: " + path);
          }
          target.includes.push_back(std::move(projected));
        }
        for (const auto &group : declared.definitions)
          if (group.visibility != n::UsageVisibility::private_) target.definitions.push_back(group);
        for (const auto &requirement : declared.compileRequirements)
          if (requirement.visibility != n::UsageVisibility::private_) target.compileRequirements.push_back(requirement);
        if (compiled && result.toolchain.compilerFamily == "msvc")
        {
          const auto actual = built.plan.compileRequirements.find(producerName);
          if (actual == built.plan.compileRequirements.end() || !actual->second.msvcRuntime)
            reject("compiled SDK library lacks a retained MSVC runtime setting");
          n::NativeCompileOptions runtime;
          runtime.msvcRuntime = actual->second.msvcRuntime;
          target.compileRequirements.push_back({n::UsageVisibility::public_, runtime});
        }
        if (std::any_of(declared.configuredHeaders.begin(), declared.configuredHeaders.end(), [](const auto &header) {
              return header.visibility != n::UsageVisibility::private_; }) ||
            std::any_of(declared.generatedIncludes.begin(), declared.generatedIncludes.end(), [](const auto &include) {
              return include.visibility != n::UsageVisibility::private_; }) ||
            std::any_of(declared.pathDefinitions.begin(), declared.pathDefinitions.end(), [](const auto &definition) {
              return definition.visibility != n::UsageVisibility::private_; }))
          reject("public generated files or path-valued definitions need an explicit relocatable SDK inventory");
      }
      if (target.kind != n::TargetKind::interface_library)
      {
        // Imports do not compile sources. Export their minimum language modes
        // through the existing interface-library usage contract instead.
        if (publicTarget && (target.cxxStandard || target.cStandard))
        {
          if (result.project.targets.size() >= 4095) reject("projected SDK exceeds its 4096-target budget");
          n::NativeTarget language;
          language.name = target.name + "-usage"; language.kind = n::TargetKind::interface_library;
          language.defaultBuild = false;
          language.cxxStandard = target.cxxStandard; language.cStandard = target.cStandard;
          target.uses.push_back({n::UsageVisibility::public_, language.name});
          result.project.targets.push_back(std::move(language));
        }
        target.cxxStandard.reset(); target.cStandard.reset();
        const auto qualified = built.plan.targetNames.find(producerName);
        const auto artifact = artifacts.find(qualified == built.plan.targetNames.end() ? producerName : qualified->second);
        if (artifact == artifacts.end() || artifact->second->kind != target.kind || artifact->second->linkFile.empty())
          reject("selected library lacks its native build artifact and link operand");
        const auto &output = *artifact->second;
        const auto directory = "lib/" + target.name + '/';
        target.artifact = directory + util::native_path_text(output.linkFile.filename());
        file(output.linkFile, *target.artifact, true);
        if (target.kind == n::TargetKind::shared_library)
        {
          const auto image = declared.runtime && declared.runtime->file ?
              owner.sourceRoot / util::native_path_from_text(*declared.runtime->file) : output.path;
          const auto runtime = n::inspect_native_runtime(image, platform, issue);
          if (!runtime || !runtime->sharedLibrary || !runtime->name) reject("shared library lacks a validated loader identity: " + issue);
          auto name = *runtime->name;
          if (platform.operatingSystem == n::NativeOperatingSystem::macos && name.starts_with("@rpath/"))
            name.erase(0, std::string_view{"@rpath/"}.size());
          target.runtime = n::NativeImportedRuntime{name, {}, {}};
          sharedImages.emplace(target.name, SharedImage{image, name});
          for (const auto &dependency : runtime->dependencies)
            if (n::native_platform_runtime_name(dependency, platform)) target.runtime->system.push_back(dependency);
          if (image != output.linkFile)
          {
            target.runtime->file = directory + util::native_path_text(image.filename());
            file(image, *target.runtime->file, true);
          }
          for (const auto &search : runtime->searchPaths)
            if (search != (platform.operatingSystem == n::NativeOperatingSystem::macos ? "@loader_path" : "$ORIGIN"))
              reject("shared library has runtime paths not representable by an ordinary SDK import");
        }
        for (const auto &associated : output.associatedFiles)
        {
          if (associated.kind == n::NativeAssociatedArtifactKind::optional_import_library)
          {
            std::error_code error;
            if (!fs::exists(associated.path, error) && !error) continue;
          }
          file(associated.path, directory + util::native_path_text(associated.path.filename()),
              associated.kind == n::NativeAssociatedArtifactKind::optional_import_library);
        }
      }
      if (result.project.targets.size() >= 4096) reject("projected SDK exceeds its 4096-target budget");
      result.project.targets.push_back(std::move(target));
    }
    // Ordinary SDK imports require loader-relative images. Preserve that
    // contract when the verified libraries are placed in distinct SDK target
    // directories: each shared image receives its declared runtime closure.
    // Resolution stays in Engine; this is only an explicit file projection.
    for (const auto &target : result.project.targets)
      if (target.kind == n::TargetKind::shared_library)
      {
        const auto dependencies = n::resolve_target_closure(result.project.targets, {target.name}, false);
        if (!dependencies.valid()) reject(dependencies.issues.front());
        const auto directory = "lib/" + target.name + '/';
        for (const auto &[name, image] : sharedImages)
          if (name != target.name && dependencies.selected.contains(name)) file(image.source, directory + image.name, true);
      }
    if (result.effectiveLibstdcxxAbi)
    {
      if (result.project.targets.size() >= 4096) reject("projected SDK exceeds its 4096-target budget");
      n::NativeTarget abi;
      abi.name = "vix-sdk-libstdcxx-abi"; abi.kind = n::TargetKind::interface_library; abi.defaultBuild = false;
      abi.definitions.push_back({n::UsageVisibility::interface_, {"_GLIBCXX_USE_CXX11_ABI=" + *result.effectiveLibstdcxxAbi}});
      for (auto &target : result.project.targets)
        if (std::any_of(result.components.begin(), result.components.end(), [&](const auto &entry) { return entry.second == target.name; }))
          target.uses.push_back({target.kind == n::TargetKind::interface_library ?
              n::UsageVisibility::interface_ : n::UsageVisibility::public_, abi.name});
      result.project.targets.push_back(std::move(abi));
    }
    const auto validation = n::validate_native_project(result.project);
    if (!validation.valid()) reject(validation.issues.front().message);
    revalidate();
    return {std::move(result), {}};
  }
  catch (const fs::filesystem_error &)
  { return {{}, Error{ErrorCode::invalid_distribution, "native SDK export contains an unavailable filesystem path"}}; }
  catch (const std::exception &error)
  { return {{}, Error{ErrorCode::invalid_distribution, error.what()}}; }
}
