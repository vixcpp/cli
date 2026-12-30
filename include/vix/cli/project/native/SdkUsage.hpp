/** @file SdkUsage.hpp */
#ifndef VIX_CLI_PROJECT_NATIVE_SDK_USAGE_HPP
#define VIX_CLI_PROJECT_NATIVE_SDK_USAGE_HPP

#include <vix/engine/NativeUsage.hpp>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace vix::cli::project::native
{
  using vix::engine::native::NativeSdkComponent;
  using vix::engine::native::NativeSdkUsage;

  [[nodiscard]] std::optional<NativeSdkUsage>
  load_native_sdk_usage(const std::filesystem::path &prefix,
                        const std::vector<std::string> &requiredComponents,
                        std::string &diagnostic,
                        bool selectAllAvailable = false,
                        std::optional<vix::engine::native::NativeSourcePlatform> expectedPlatform = std::nullopt);
} // namespace vix::cli::project::native

#endif
