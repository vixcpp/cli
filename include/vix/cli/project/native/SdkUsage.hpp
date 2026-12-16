/** @file SdkUsage.hpp */
#ifndef VIX_CLI_PROJECT_NATIVE_SDK_USAGE_HPP
#define VIX_CLI_PROJECT_NATIVE_SDK_USAGE_HPP

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace vix::cli::project::native
{
  struct NativeSdkComponent
  {
    std::string name;
    std::string kind;
    std::vector<std::filesystem::path> includes;
    std::filesystem::path library;
    std::vector<std::string> definitions;
    std::vector<std::string> compileOptions;
    std::vector<std::string> requiresComponents;
    std::vector<std::string> systemRequirements;
    std::vector<std::string> managedRequirements;
    std::vector<std::string> linkOptions;
  };

  struct NativeSdkUsage
  {
    std::filesystem::path prefix;
    std::string distribution;
    std::string fingerprint;
    std::string libstdcxxAbi;
    std::map<std::string, NativeSdkComponent> components;
    std::map<std::string, std::filesystem::path> managedLibraries;
    std::map<std::string, std::string> managedRuntimeNames;
    std::map<std::string, std::string> managedLibraryDigests;
  };

  [[nodiscard]] std::optional<NativeSdkUsage>
  load_native_sdk_usage(const std::filesystem::path &prefix,
                        const std::vector<std::string> &requiredComponents,
                        std::string &diagnostic,
                        bool selectAllAvailable = false);
} // namespace vix::cli::project::native

#endif
