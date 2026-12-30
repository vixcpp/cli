#include <vix/cli/project/native/NativeBuildPlanner.hpp>
#include <set>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeToolchain.hpp>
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
        const NativeToolchainIdentity *toolchain = nullptr)
    {
      std::vector<std::string> components;
      const auto selection = vix::engine::native::resolve_targets(targets, requested, roots);
      if (!selection.valid()) return std::nullopt;
      for (const auto &target : targets)
        if (selection.selected.contains(target.name))
        for (const auto &requirement : target.sdkRequirements)
          components.push_back(requirement.component);
      if (components.empty()) return std::nullopt;
      return load_native_sdk_usage(prefix, components, error, false, toolchain ?
          std::optional{vix::engine::native::native_source_platform_from_compiler_target(toolchain->compilerTarget)} : std::nullopt);
    }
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
    return vix::engine::native::plan_native_project(project, root, build,
        std::move(compiler), std::move(identity), profile, diagnostics, target, sdk,
        std::move(abi), usage, nullptr, cToolchain);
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
      const NativeToolchainIdentity *targetToolchain)
  {
    if (!graph.valid()) { NativeBuildPlan failed; failed.issues.push_back(
        "verified native package graph is unavailable"); return failed; }
    std::vector<NativeTarget> targets;
    for (const auto &entry : graph.resolvedTargets)
    { auto value = entry.target; value.name = entry.buildName;
      value.uses = entry.resolvedUses; targets.push_back(std::move(value)); }
    std::set<std::string> roots;
    for (const auto &value : project.targets) if (value.defaultBuild && !value.hostTool) roots.insert(value.name);
    std::string error;
    auto usage = resolve_usage(targets, sdk, error, target, defaultTargets.empty() ? roots : defaultTargets, targetToolchain);
    if (!error.empty()) { NativeBuildPlan failed; failed.issues.push_back(
        "native SDK usage metadata is unavailable: " + error); return failed; }
    return vix::engine::native::plan_resolved_native_graph(project, graph.resolvedTargets,
        root, build, std::move(compiler), std::move(identity), profile, diagnostics,
        target, sdk, std::move(abi), usage, observation, cToolchain, defaultTargets, compileTest, generated,
        nullptr, vix::engine::native::NativeBuildRole::target, controls, {}, compilerInputs, targetToolchain);
  }
}
