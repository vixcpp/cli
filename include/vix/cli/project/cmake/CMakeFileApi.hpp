/**
 * @file CMakeFileApi.hpp
 * @brief Internal reader for CMake's configured File API metadata.
 */
#ifndef VIX_CLI_PROJECT_CMAKE_CMAKE_FILE_API_HPP
#define VIX_CLI_PROJECT_CMAKE_CMAKE_FILE_API_HPP

#include <optional>
#include <string>
#include <vector>

#include <vix/cli/project/ProjectError.hpp>
#include <vix/cli/project/Project.hpp>

namespace vix::cli::project::cmake
{
  struct CMakeFileApiResult
  {
    std::optional<ProjectError> error;
    [[nodiscard]] bool success() const noexcept { return !error.has_value(); }
  };

  struct CMakeFileApiTarget
  {
    std::string id;
    std::string name;
    std::string nameOnDisk;
    std::string type;
    bool generatorProvided{false};
    bool imported{false};
    bool abstract{false};
    std::vector<Path> artifacts;
    // Formatting ownership only; absent metadata must not broaden discovery.
    Path sourceDirectory{};
    std::vector<Path> formattingSources{};
    std::vector<Path> generatedSources{};
  };

  struct CMakeFileApiConfiguration
  {
    std::string name;
    std::vector<CMakeFileApiTarget> targets;
  };

  struct CMakeFileApiCodemodel
  {
    int major{0};
    int minor{0};
    Path sourceRoot;
    Path buildRoot;
    std::string projectName;
    std::vector<CMakeFileApiConfiguration> configurations;
  };

  struct CMakeFileApiCodemodelResult
  {
    std::optional<CMakeFileApiCodemodel> codemodel;
    std::optional<ProjectError> error;
    [[nodiscard]] bool success() const noexcept { return codemodel.has_value(); }
  };

  struct CMakeFileApiToolchain
  {
    std::string language;
    Path compiler;
    std::string compilerId;
    std::string version;
    // Absent means CMake did not report a target, never the host target.
    std::optional<std::string> target;
  };

  struct CMakeFileApiToolchainsResult
  {
    std::vector<CMakeFileApiToolchain> toolchains;
    std::optional<ProjectError> error;
    [[nodiscard]] bool success() const noexcept { return !error.has_value(); }
  };

  /** Creates Vix's stateless codemodel-v2 and toolchains-v1 queries. No execution. */
  [[nodiscard]] CMakeFileApiResult prepare_cmake_file_api_query(const Path &buildRoot);

  /** Reads the current Vix client reply and follows its JSON references. */
  [[nodiscard]] CMakeFileApiCodemodelResult load_cmake_file_api_codemodel(
      const Path &buildRoot);
  /** Bounded configured compiler facts, without executing or guessing tools. */
  [[nodiscard]] CMakeFileApiToolchainsResult load_cmake_file_api_toolchains(
      const Path &buildRoot);
} // namespace vix::cli::project::cmake

#endif // VIX_CLI_PROJECT_CMAKE_CMAKE_FILE_API_HPP
