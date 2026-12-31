/** @file PackageBuildGraph.hpp
 *  Verified locked target graph and deterministic CMake projection.
 */
#ifndef VIX_CLI_PROJECT_NATIVE_PACKAGE_BUILD_GRAPH_HPP
#define VIX_CLI_PROJECT_NATIVE_PACKAGE_BUILD_GRAPH_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <vix/cli/project/native/Models.hpp>
#include <vix/cli/project/native/PackageContentStore.hpp>
#include <vix/engine/SanitizerMode.hpp>
#include <vix/engine/NativeBuildGraph.hpp>
#include <vix/engine/NativePlatform.hpp>
#include <vix/engine/NativeValidation.hpp>

namespace vix::cli::project::native
{
  struct MaterializedLockedPackage
  {
    std::string nodeId;
    PackageContentId content;
    std::filesystem::path root;
    // Optional provider-owned shared build state, outside the verified source
    // materialization. Engine still validates every cached publication.
    std::filesystem::path buildStateRoot{};
  };

  enum class PackageBuildGraphIssueCode
  {
    invalid_project,
    invalid_lockfile,
    missing_materialization,
    unexpected_materialization,
    missing_package_metadata,
    invalid_package_contract,
    invalid_native_package,
    target_collision,
    missing_declared_target,
    invalid_package_dependency,
    filesystem_failure
  };

  struct PackageBuildGraphIssue
  {
    PackageBuildGraphIssueCode code{PackageBuildGraphIssueCode::invalid_project};
    std::string subject;
    std::string message;
  };

  struct PackageBuildGraphResult
  {
    struct CMakePackage
    {
      std::string nodeId;
      std::filesystem::path sourceRoot;
      std::string configName;
      std::vector<std::string> exportedTargets;
    };
    using ResolvedTarget = vix::engine::native::ResolvedNativeTarget;
    std::vector<ResolvedTarget> resolvedTargets;
    std::vector<CMakePackage> cmakePackages;
    std::optional<std::string> cmakeLists;
    std::vector<PackageBuildGraphIssue> issues;
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };

  enum class RootImportAvailability { required, deferred_to_native_plan };
  // Deferring applies only to the local root, never locked package contents.
  // The native planner must verify every selected imported artifact before use.
  [[nodiscard]] PackageBuildGraphResult resolve_package_build_graph(
    const NativeProject &project, const std::filesystem::path &projectRoot,
    const Lockfile &lockfile, const std::vector<MaterializedLockedPackage> &packages,
    RootImportAvailability imports,
    const vix::engine::native::NativeSourcePlatform *platform = nullptr,
    vix::engine::native::ConditionalInputAvailability conditional = vix::engine::native::ConditionalInputAvailability::selected_platform);

  // Validates the exact locked, materialized graph and resolves package-scoped
  // target edges without emitting backend configuration or running a build.
  [[nodiscard]] PackageBuildGraphResult resolve_package_build_graph(
    const NativeProject &project,
    const std::filesystem::path &projectRoot,
    const Lockfile &lockfile,
    const std::vector<MaterializedLockedPackage> &packages);

  // Resolve a locked, materialized graph and emit its CMake compatibility
  // projection. Performs no acquisition, writes, or build execution.
  [[nodiscard]] PackageBuildGraphResult generate_package_build_graph(
    const NativeProject &project,
    const std::filesystem::path &projectRoot,
    const Lockfile &lockfile,
    const std::vector<MaterializedLockedPackage> &packages,
    vix::engine::SanitizerMode diagnosticMode = vix::engine::SanitizerMode::None);

  // Project an already verified graph for the bounded CMake compatibility
  // route. Backend selection and generation must consume one resolved graph.
  // Unsupported native semantics fail explicitly; they are never dropped to
  // produce an apparently successful compatibility configuration.
  [[nodiscard]] PackageBuildGraphResult generate_package_build_graph(
    const NativeProject &project, PackageBuildGraphResult resolved,
    vix::engine::SanitizerMode diagnosticMode);
} // namespace vix::cli::project::native

#endif // VIX_CLI_PROJECT_NATIVE_PACKAGE_BUILD_GRAPH_HPP
