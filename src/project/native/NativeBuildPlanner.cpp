#include <vix/cli/project/native/NativeBuildPlanner.hpp>
#include <set>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
namespace vix::cli::project::native
{
  std::string native_compiler_environment_identity(std::string_view compiler,
      const std::filesystem::path &workingDirectory, const NativeToolchainIdentity *cToolchain, std::string_view compilerTarget)
  { return vix::engine::native::native_compiler_environment_identity(compiler, nullptr, workingDirectory, cToolchain, nullptr, nullptr, nullptr, compilerTarget); }
  namespace
  {
    std::optional<NativeSdkUsage> resolve_usage(const std::vector<NativeTarget> &targets,
        const std::filesystem::path &prefix, std::string &error,
        const std::optional<std::string> &requested, const std::set<std::string> &roots = {},
        const NativeToolchainIdentity *toolchain = nullptr,
        const vix::engine::native::NativeSourcePlatform *platform = nullptr, bool produceFinal = true)
    {
      if (std::none_of(targets.begin(), targets.end(), [](const auto &target) { return !target.sdkRequirements.empty(); }))
        return std::nullopt;
      auto projected = targets;
      for (auto &target : projected)
        if (!target.artifactUses.empty())
        {
          auto selected = vix::engine::native::select_native_artifact_uses(target, toolchain ?
              vix::engine::native::native_source_platform_from_compiler_target(toolchain->compilerTarget) :
              platform ? *platform : vix::engine::native::native_host_source_platform());
          if (!selected.valid()) { error = selected.issues.front(); return std::nullopt; }
          target = std::move(*selected.target);
        }
      const auto selection = vix::engine::native::native_sdk_components(projected, requested, roots, produceFinal);
      if (!selection.valid()) { error = selection.issues.front(); return std::nullopt; }
      if (selection.components.empty()) return std::nullopt;
      return load_native_sdk_usage(prefix, selection.components, error, false, toolchain ?
          std::optional{vix::engine::native::native_source_platform_from_compiler_target(toolchain->compilerTarget)} :
          platform ? std::optional{*platform} : std::nullopt);
    }
  }
  std::optional<NativeSdkUsage> resolve_native_graph_sdk_usage(
      const PackageBuildGraphResult &graph, const std::filesystem::path &prefix,
      std::string &diagnostic, const std::optional<std::string> &target,
      const std::set<std::string> &defaultTargets,
      const vix::engine::native::NativeSourcePlatform &platform,
      const vix::engine::native::NativeBuildControls *controls)
  {
    if (!graph.valid()) { diagnostic = "verified native package graph is unavailable"; return std::nullopt; }
    const auto bound = vix::engine::native::resolve_native_target_bindings(graph.resolvedTargets);
    if (!bound.valid()) { diagnostic = bound.issues.front(); return std::nullopt; }
    return resolve_usage(bound.targets, prefix, diagnostic, target, defaultTargets, nullptr, &platform,
        !controls || vix::engine::native::native_emission_requires_final_artifact(*controls));
  }
  NativeBuildPlan plan_native_project(const NativeProject &project,
      const std::filesystem::path &root, const std::filesystem::path &build,
      std::string compiler, std::string identity, std::string_view profile,
      vix::engine::SanitizerMode diagnostics, const std::optional<std::string> &target,
      const std::filesystem::path &sdk, std::string abi, const NativeToolchainIdentity *cToolchain)
  {
    std::string error;
    auto usage = resolve_usage(project.targets, sdk, error, target);
    if (!error.empty()) { NativeBuildPlan failed; failed.issues.push_back(
        "native SDK usage metadata is unavailable: " + error); return failed; }
    auto plan = vix::engine::native::plan_native_project(project, root, build,
        std::move(compiler), std::move(identity), profile, diagnostics, target, sdk,
        std::move(abi), usage, nullptr, cToolchain);
    if (usage)
    {
      const auto inputs = native_sdk_configuration_inputs(*usage);
      plan.configurationInputs.insert(plan.configurationInputs.end(), inputs.begin(), inputs.end());
    }
    return plan;
  }
  NativeBuildPlan plan_resolved_native_graph(const NativeProject &project,
      const PackageBuildGraphResult &graph, const std::filesystem::path &root,
      const std::filesystem::path &build, std::string compiler, std::string identity,
      std::string_view profile, vix::engine::SanitizerMode diagnostics,
      const std::optional<std::string> &target, const std::filesystem::path &sdk,
      std::string abi, const NativeToolchainIdentity *cToolchain,
      const std::set<std::string> &defaultTargets,
      const vix::engine::process::ObservationOptions *observation,
      const TestRegistration *compileTest, const vix::engine::native::NativeGeneratedInputs *generated,
      const vix::engine::native::NativeBuildControls *controls, vix::engine::InputFingerprintSession *compilerInputs,
      const NativeToolchainIdentity *targetToolchain,
      const vix::engine::native::NativeToolchainEnvironment *environment)
  {
    if (!graph.valid()) { NativeBuildPlan failed; failed.issues.push_back(
        "verified native package graph is unavailable"); return failed; }
    auto bound = vix::engine::native::resolve_native_target_bindings(graph.resolvedTargets);
    if (!bound.valid()) { NativeBuildPlan failed; failed.issues = std::move(bound.issues); return failed; }
    std::set<std::string> roots;
    for (const auto &value : project.targets)
      if (value.defaultBuild && !value.hostTool && !vix::engine::native::native_target_is_imported(value) && value.kind != TargetKind::interface_library)
        roots.insert(value.name);
    std::string error;
    auto usage = resolve_usage(bound.targets, sdk, error, target, defaultTargets.empty() ? roots : defaultTargets,
        targetToolchain, nullptr, !compileTest && (!controls || vix::engine::native::native_emission_requires_final_artifact(*controls)));
    if (!error.empty()) { NativeBuildPlan failed; failed.issues.push_back(
        "native SDK usage metadata is unavailable: " + error); return failed; }
    auto plan = vix::engine::native::plan_resolved_native_graph(project, graph.resolvedTargets,
        root, build, std::move(compiler), std::move(identity), profile, diagnostics,
        target, sdk, std::move(abi), usage, observation, cToolchain, defaultTargets, compileTest, generated,
        environment, vix::engine::native::NativeBuildRole::target, controls, {}, compilerInputs, targetToolchain);
    if (usage)
    {
      const auto inputs = native_sdk_configuration_inputs(*usage);
      plan.configurationInputs.insert(plan.configurationInputs.end(), inputs.begin(), inputs.end());
    }
    return plan;
  }
}
