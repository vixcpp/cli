#ifndef VIX_CLI_PROJECT_CMAKE_EXTERNAL_CONFIGURE_PRESET_HPP
#define VIX_CLI_PROJECT_CMAKE_EXTERNAL_CONFIGURE_PRESET_HPP

#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>

namespace vix::cli::project::cmake
{
  struct ExternalConfigurePreset
  {
    std::string name;
    std::string generator;
    std::string buildType;
    std::set<std::string> cacheVariables;
    bool generatorSpecified{false};
    std::string inputIdentity;
    std::optional<std::filesystem::path> toolchainFile;
    std::optional<std::filesystem::path> alternateToolchainFile;
    std::optional<std::string> cxxCompiler;
    std::optional<std::string> alternateCxxCompiler;
    bool requiresFreshConfigure{false};
  };

  struct ExternalConfigurePresetResult
  {
    std::optional<ExternalConfigurePreset> preset;
    std::string error;
  };

  [[nodiscard]] ExternalConfigurePresetResult resolve_external_configure_preset(
      const std::filesystem::path &projectRoot, std::string_view requested,
      std::string_view defaultGenerator, std::string_view defaultBuildType);

  [[nodiscard]] std::optional<std::string> external_environment_value(std::string_view name);
  [[nodiscard]] std::string external_cmake_environment_identity(
      std::string_view contents, bool generatorEnvironmentRelevant);
}

#endif
