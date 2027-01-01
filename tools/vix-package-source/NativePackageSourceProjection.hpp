#ifndef VIX_CLI_NATIVE_PACKAGE_SOURCE_PROJECTION_HPP
#define VIX_CLI_NATIVE_PACKAGE_SOURCE_PROJECTION_HPP
#include <map>
#include <set>
#include <vix/cli/project/native/Models.hpp>
#include <vix/engine/NativeWorkspace.hpp>

namespace vix::cli::project::native::detail
{
  struct NativePackageExternalSource
  {
    PackageRequirement requirement;
    std::string exportName;
  };
  struct NativePackageSourceRequest
  {
    std::string name;
    // Workspace-qualified source target -> target name in the package.
    std::map<std::string, std::string> targets;
    // Already chosen package boundaries, not another dependency resolver.
    std::map<std::string, NativePackageExternalSource> externalTargets;
    // External CMake consumption only. These explicit provider boundaries
    // never become Registry requirements or a runnable native manifest.
    bool compatibilityOnly{false};
    std::map<std::string, std::string> externalCmakeTargets;
    std::set<std::string> optionalExternalCmakeTargets;
  };
  struct NativePackageSourceProjection
  {
    NativeProject project;
    std::string manifest;
    // Physical source owner -> package-relative destination. The caller must
    // prepare verified source files and licenses there before publication.
    std::map<std::filesystem::path, std::filesystem::path> owners;
    std::vector<std::string> issues;
    bool compatibilityOnly{false};
    std::map<std::string, std::string> externalCmakeTargets;
    [[nodiscard]] bool valid() const noexcept { return issues.empty() && (!manifest.empty() || compatibilityOnly); }
  };
  // Pure preparation of a source package from Engine's resolved local graph.
  // No acquisition, execution, source copying or publication occurs here.
  // Generated/host/imported closures require an explicit export contract and
  // are rejected rather than silently losing their owner-relative semantics.
  [[nodiscard]] NativePackageSourceProjection
  project_native_package_sources(const vix::engine::native::NativeWorkspace &workspace,
                                 const NativePackageSourceRequest &request);
} // namespace vix::cli::project::native::detail
#endif
