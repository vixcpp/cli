/** @file NativeBuildPlanner.hpp */
#ifndef VIX_CLI_PROJECT_NATIVE_NATIVE_BUILD_PLANNER_HPP
#define VIX_CLI_PROJECT_NATIVE_NATIVE_BUILD_PLANNER_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <vix/cli/project/native/Models.hpp>
#include <vix/cli/project/native/PackageBuildGraph.hpp>
#include <vix/cli/project/native/SdkUsage.hpp>
#include <vix/engine/BuildTask.hpp>
#include <vix/engine/ExecutionResult.hpp>
#include <vix/engine/SanitizerMode.hpp>

namespace vix::cli::project::native
{
  struct NativePlannedArtifact
  {
    std::string target;
    TargetKind kind{TargetKind::executable};
    std::filesystem::path path;
  };

  struct NativeBuildPlan
  {
    struct Publication
    {
      struct LinkInput
      {
        std::filesystem::path actualPath;
        std::filesystem::path stablePath;
        std::string contentIdentityAtPlan;
      };
      struct DependencySnapshot
      {
        std::filesystem::path path;
        std::string contentHash;
        std::filesystem::file_time_type modified{};
      };
      std::string taskId;
      std::filesystem::path temporaryPath;
      std::filesystem::path finalPath;
      std::filesystem::path temporaryDependencyFile;
      std::filesystem::path finalDependencyFile;
      std::filesystem::path source;
      std::string sourceInputHashAtPlan;
      std::filesystem::file_time_type sourceModifiedAtPlan{};
      std::filesystem::file_time_type dependencyObservationTime{};
      std::vector<DependencySnapshot> dependenciesAtPlan;
      std::vector<std::filesystem::path> includeSearchRootsAtPlan;
      std::vector<std::filesystem::path> includeDirectoriesAtPlan;
      std::string includeDirectoryIdentityAtPlan;
      std::string commandHash;
      std::string buildFingerprint;
      std::vector<LinkInput> linkInputs;
      bool compileObject{false};
    };
    std::filesystem::path projectRoot;
    std::filesystem::path buildRoot;
    std::string compiler;
    std::string compilerIdentity;
    std::string configurationIdentity;
    std::string requestedTarget;
    std::optional<NativeSdkUsage> sdkUsage;
    std::vector<vix::engine::BuildTask> tasks;
    std::vector<NativePlannedArtifact> artifacts;
    std::vector<Publication> publications;
    std::vector<std::string> cachedObjects;
    std::vector<std::string> issues;
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };

  [[nodiscard]] std::string native_compiler_environment_identity(std::string_view compiler);

  // Plans validated package-free native manifest targets into Engine tasks.
  [[nodiscard]] NativeBuildPlan plan_native_project(
      const NativeProject &project, const std::filesystem::path &projectRoot,
      const std::filesystem::path &buildRoot, std::string compiler,
      std::string compilerIdentity, std::string_view profile,
      vix::engine::SanitizerMode diagnostics,
      const std::optional<std::string> &target = std::nullopt,
      const std::filesystem::path &sdkPrefix = {},
      std::string compilerLibstdcxxAbi = {});

  [[nodiscard]] NativeBuildPlan plan_resolved_native_graph(
      const NativeProject &rootProject, const PackageBuildGraphResult &graph,
      const std::filesystem::path &projectRoot,
      const std::filesystem::path &buildRoot, std::string compiler,
      std::string compilerIdentity, std::string_view profile,
      vix::engine::SanitizerMode diagnostics,
      const std::optional<std::string> &target = std::nullopt,
      const std::filesystem::path &sdkPrefix = {},
      std::string compilerLibstdcxxAbi = {});

  [[nodiscard]] bool
  publish_native_plan_outputs(const NativeBuildPlan &plan,
                              const vix::engine::ExecutionResult &result,
                              std::string &diagnostic);
} // namespace vix::cli::project::native

#endif
