#ifndef VIX_CLI_DISTRIBUTION_NATIVE_SDK_ASSEMBLY_HPP
#define VIX_CLI_DISTRIBUTION_NATIVE_SDK_ASSEMBLY_HPP
#include <vix/cli/distribution/NativeSdkExport.hpp>
#include <atomic>
namespace vix::cli::distribution
{
  struct NativeSdkAssembly
  {
    std::filesystem::path prefix;
    std::vector<NativeSdkExportFile> files;
    bool unchanged{false};
  };
  // Prepare an immutable native SDK candidate in an existing, caller-owned
  // output parent outside the workspace. Reuse Engine's operation lock and the
  // installer's validated-tree promotion/cleanup. Existing different content
  // is never overwritten. Version selection, source authentication, licensing
  // and official release signing remain the release preparer's policy.
  [[nodiscard]] Result<NativeSdkAssembly> assemble_native_sdk(
      const vix::engine::native::NativeWorkspace &workspace,
      const vix::engine::NativeBuildResult &built,
      const std::map<std::string, std::string> &components,
      const std::filesystem::path &prefix, std::string_view distributionRevision,
      const std::atomic<bool> *stopRequested = nullptr);
  // An explicit release-preparation version additionally emits the relocatable
  // CMake compatibility projection inside the same verified transaction.
  // Generating those files does not require CMake to be installed or executed.
  [[nodiscard]] Result<NativeSdkAssembly> assemble_native_sdk(
      const vix::engine::native::NativeWorkspace &workspace,
      const vix::engine::NativeBuildResult &built,
      const std::map<std::string, std::string> &components,
      const std::filesystem::path &prefix, std::string_view distributionRevision,
      const std::atomic<bool> *stopRequested,
      const vix::engine::native::Version &distributionVersion,
      const std::map<std::string, std::string> &compatibilityTargets = {});
}
#endif
