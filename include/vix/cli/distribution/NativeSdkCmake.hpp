#ifndef VIX_CLI_DISTRIBUTION_NATIVE_SDK_CMAKE_HPP
#define VIX_CLI_DISTRIBUTION_NATIVE_SDK_CMAKE_HPP
#include <vix/cli/distribution/NativeSdkExport.hpp>

namespace vix::cli::distribution
{
  // Pure compatibility projection from the verified native SDK inventory.
  // Returned paths are SDK-relative; no CMake discovery or process execution
  // participates in deciding which libraries/headers belong to the SDK.
  [[nodiscard]] Result<std::map<std::string, std::string>> project_native_sdk_cmake(
      const NativeSdkExport &sdk, const vix::engine::native::Version &version);
}
#endif
