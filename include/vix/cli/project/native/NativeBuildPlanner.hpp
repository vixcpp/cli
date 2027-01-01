/** @file NativeBuildPlanner.hpp */
#ifndef VIX_CLI_PROJECT_NATIVE_NATIVE_BUILD_PLANNER_HPP
#define VIX_CLI_PROJECT_NATIVE_NATIVE_BUILD_PLANNER_HPP

#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include <vix/cli/project/native/Models.hpp>
#include <vix/cli/project/native/PackageBuildGraph.hpp>
#include <vix/cli/project/native/SdkUsage.hpp>
#include <vix/engine/BuildTask.hpp>
#include <vix/engine/NativeBuildPlanner.hpp>
#include <vix/engine/ExecutionResult.hpp>
#include <vix/engine/SanitizerMode.hpp>

namespace vix::cli::project::native
{
  using vix::engine::native::NativePlannedArtifact;
  using vix::engine::native::NativeToolchainIdentity;
  using vix::engine::native::NativeBuildPlan;
  using vix::engine::native::publish_native_plan_outputs;
  [[nodiscard]] std::string native_compiler_environment_identity(std::string_view compiler,
      const std::filesystem::path &workingDirectory = {},
      const NativeToolchainIdentity *cToolchain = nullptr, std::string_view compilerTarget = {});

  // Provider-owned SDK metadata for a selected, already verified native graph.
  // Engine still checks it against the actual compiler and artifact platform.
  [[nodiscard]] std::optional<NativeSdkUsage> resolve_native_graph_sdk_usage(
      const PackageBuildGraphResult &graph, const std::filesystem::path &prefix,
      std::string &diagnostic, const std::optional<std::string> &target,
      const std::set<std::string> &defaultTargets,
      const vix::engine::native::NativeSourcePlatform &platform,
      const vix::engine::native::NativeBuildControls *controls = nullptr);

  // Plans validated package-free native manifest targets into Engine tasks.
  [[nodiscard]] NativeBuildPlan plan_native_project(
      const NativeProject &project, const std::filesystem::path &projectRoot,
      const std::filesystem::path &buildRoot, std::string compiler,
      std::string compilerIdentity, std::string_view profile,
      vix::engine::SanitizerMode diagnostics,
      const std::optional<std::string> &target = std::nullopt,
      const std::filesystem::path &sdkPrefix = {},
      std::string compilerLibstdcxxAbi = {},
      const NativeToolchainIdentity *cToolchain = nullptr);

  [[nodiscard]] NativeBuildPlan plan_resolved_native_graph(
      const NativeProject &rootProject, const PackageBuildGraphResult &graph,
      const std::filesystem::path &projectRoot,
      const std::filesystem::path &buildRoot, std::string compiler,
      std::string compilerIdentity, std::string_view profile,
      vix::engine::SanitizerMode diagnostics,
      const std::optional<std::string> &target = std::nullopt,
      const std::filesystem::path &sdkPrefix = {},
      std::string compilerLibstdcxxAbi = {},
      const NativeToolchainIdentity *cToolchain = nullptr,
      const std::set<std::string> &defaultTargets = {},
      const vix::engine::process::ObservationOptions *observation = nullptr,
      const TestRegistration *compileTest = nullptr,
      const vix::engine::native::NativeGeneratedInputs *generated = nullptr,
      const vix::engine::native::NativeBuildControls *controls = nullptr,
      vix::engine::InputFingerprintSession *compilerInputs = nullptr,
      const NativeToolchainIdentity *targetToolchain = nullptr,
      const vix::engine::native::NativeToolchainEnvironment *environment = nullptr);

 } // namespace vix::cli::project::native
#endif
