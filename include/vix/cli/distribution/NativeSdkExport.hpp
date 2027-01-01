#ifndef VIX_CLI_DISTRIBUTION_NATIVE_SDK_EXPORT_HPP
#define VIX_CLI_DISTRIBUTION_NATIVE_SDK_EXPORT_HPP

#include <vix/cli/distribution/Distribution.hpp>
#include <vix/engine/NativeBuildState.hpp>
#include <vix/engine/NativeProject.hpp>
#include <map>

namespace vix::engine { struct NativeBuildResult; }
namespace vix::engine::native { struct NativeWorkspace; }
namespace vix::cli::distribution
{
  struct NativeSdkExportFile
  {
    std::filesystem::path source;
    std::string destination;
    std::string sha256;
  };
  struct NativeSdkExport
  {
    vix::engine::native::NativeProject project;
    std::map<std::string, std::string> components;
    std::vector<NativeSdkExportFile> files;
    std::map<std::string, std::string> artifactDigests;
    vix::engine::native::NativeToolchainIdentity toolchain;
    std::string buildConfiguration;
    // Effective command-line setting of the compiled C++ closure, distinct
    // from the compiler probe's default; not a universal ABI certificate.
    std::optional<std::string> effectiveLibstdcxxAbi;
    // Explicit external compatibility names bound to the same native targets.
    // These are not new SDK components or a second dependency graph.
    std::map<std::string, std::string> compatibilityTargets;
  };

  // Project an SDK inventory from an observed workspace and one successful
  // native build of its selected library closure. The existing official SDK
  // component catalog is distribution policy; resolution/usage remain Engine's.
  // Reads only explicit files and revalidates the retained native input evidence.
  // Does not publish files, authenticate sources or certify universal C++ ABI.
  // Public generated/path-valued requirements and LTO imports currently need
  // additional relocation/link evidence and are rejected, never flattened away.
  // Loader-relative shared images retain their declared transitive runtime
  // files beside each image, using Engine's dependency closure and verified
  // native outputs; no binary rewriting or independent runtime resolver.
  [[nodiscard]] Result<NativeSdkExport> project_native_sdk_export(
      const vix::engine::native::NativeWorkspace &workspace,
      const vix::engine::NativeBuildResult &built,
      const std::map<std::string, std::string> &components,
      const std::map<std::string, std::string> &compatibilityTargets = {});
}
#endif
