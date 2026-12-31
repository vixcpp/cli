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
  // is never overwritten. Source authentication, licensing, CMake compatibility
  // files and official release signing remain the release preparer's policy.
  [[nodiscard]] Result<NativeSdkAssembly> assemble_native_sdk(
      const vix::engine::native::NativeWorkspace &workspace,
      const vix::engine::NativeBuildResult &built,
      const std::map<std::string, std::string> &components,
      const std::filesystem::path &prefix, std::string_view distributionRevision,
      const std::atomic<bool> *stopRequested = nullptr);
}
#endif
