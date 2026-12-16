#ifndef VIX_CLI_BUILD_STANDALONE_ARTIFACT_PUBLICATION_HPP
#define VIX_CLI_BUILD_STANDALONE_ARTIFACT_PUBLICATION_HPP

#include <filesystem>
#include <map>
#include <string>

namespace vix::cli::build
{
  struct StandalonePublication
  {
    bool succeeded = false;
    bool unchanged = false;
    std::filesystem::path output;
    std::string diagnostic;
  };

  struct SdkRuntimeBundle
  {
    std::string sdkFingerprint;
    std::map<std::string, std::filesystem::path> libraries;
    std::map<std::string, std::string> expectedDigests;
  };

  // A receipt next to the output binds its source path and permitted content
  // digests. Only a matching, previously published executable may be replaced.
  StandalonePublication publish_standalone_artifact(
      const std::filesystem::path &cachedBinary,
      const std::filesystem::path &source,
      const std::filesystem::path &destination,
      const SdkRuntimeBundle *runtime = nullptr);

  // Reuse the same receipt and directory lock for private native build roots.
  bool publish_sdk_runtime_bundle(const std::filesystem::path &artifactDirectory,
                                  const SdkRuntimeBundle &runtime,
                                  std::string &diagnostic);
}

#endif
