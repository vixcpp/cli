/**
 * @file ProjectDiscovery.hpp
 * @brief Canonical Vix project-location discovery.
 */
#ifndef VIX_CLI_PROJECT_PROJECT_DISCOVERY_HPP
#define VIX_CLI_PROJECT_PROJECT_DISCOVERY_HPP

#include <optional>
#include <string>
#include <string_view>

#include <vix/cli/project/ProjectError.hpp>
#include <vix/cli/project/ProjectLocation.hpp>

namespace vix::cli::project
{
  struct ProjectDiscoveryResult
  {
    std::optional<ProjectLocation> location;
    std::optional<ProjectError> error;

    [[nodiscard]] bool success() const noexcept { return location.has_value(); }
  };

  /**
   * Finds the nearest currently recognized project containing input.
   * An explicit system must exist in that nearest project; discovery never
   * skips an incompatible child project to select an ancestor instead.
   */
  [[nodiscard]] ProjectDiscoveryResult discover_project(
      const Path &input, std::optional<ProjectSystem> requestedSystem = std::nullopt);

  /** Accepts native/cmake, identical repeats, and rejects conflicting choices. */
  [[nodiscard]] bool select_project_system(std::string_view value,
      std::optional<ProjectSystem> &selection, std::string &error);

  [[nodiscard]] constexpr std::string_view project_system_name(ProjectSystem system) noexcept
  {
    return system == ProjectSystem::native_vix ? "native" : "cmake";
  }
} // namespace vix::cli::project

#endif // VIX_CLI_PROJECT_PROJECT_DISCOVERY_HPP
