/** @file Validation.hpp
 *  Pure and explicitly root-aware validation for native package models.
 */
#ifndef VIX_CLI_PROJECT_NATIVE_VALIDATION_HPP
#define VIX_CLI_PROJECT_NATIVE_VALIDATION_HPP

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <vix/cli/project/native/Models.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/NativeValidation.hpp>

namespace vix::engine::native { struct NativeSourcePlatform; }

namespace vix::cli::project::native
{
  using vix::engine::native::ConditionalInputAvailability;
  [[nodiscard]] bool valid_git_repository_identity(std::string_view repository) noexcept;

  enum class ValidationCode
  {
    unsupported_format,
    invalid_project_name,
    invalid_target_name,
    invalid_target_kind_semantics,
    duplicate_target,
    invalid_target_sources,
    duplicate_source,
    invalid_path,
    invalid_cxx_standard,
    invalid_c_standard,
    invalid_language,
    invalid_visibility,
    invalid_compile_definition,
    unknown_target,
    self_dependency,
    target_cycle,
    invalid_test,
    duplicate_package_alias,
    invalid_package_alias,
    invalid_package_identity,
    invalid_requirement,
    invalid_workspace_member,
    invalid_local_use,
    unknown_package_alias,
    duplicate_package_use,
    invalid_package_contract,
    duplicate_export,
    invalid_include_root,
    invalid_export_mapping,
    unknown_lock_node,
    duplicate_lock_root,
    duplicate_lock_node,
    duplicate_dependency_alias,
    malformed_digest,
    lock_cycle,
    noncanonical_empty_lock,
    invalid_imported_target,
    invalid_system_requirement,
    invalid_compile_requirement,
    invalid_configured_header,
    invalid_source_condition,
    invalid_feature,
    invalid_generator
  };

  using vix::engine::native::ManifestLocation;
  using ValidationLocation = ManifestLocation;

  struct ValidationIssue
  {
    ValidationCode code{ValidationCode::invalid_project_name};
    std::string subject;
    std::string message;
    std::optional<ValidationLocation> location;
  };

  struct ValidationResult
  {
    std::vector<ValidationIssue> issues;
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };

  [[nodiscard]] std::string_view to_string(ValidationCode code) noexcept;
  [[nodiscard]] bool valid_package_alias(std::string_view value) noexcept;
  [[nodiscard]] bool valid_registry_id(std::string_view value) noexcept;
  [[nodiscard]] bool valid_registry_name(std::string_view value) noexcept;
  [[nodiscard]] bool valid_semver(const Version &version) noexcept;
  [[nodiscard]] bool valid_requirement(const VersionRequirement &requirement) noexcept;
  [[nodiscard]] bool valid_package_content_digest(std::string_view value) noexcept;
  [[nodiscard]] std::string normalize_project_relative_path(std::string_view path);

  [[nodiscard]] ValidationResult validate_native_project(const NativeProject &project);
  [[nodiscard]] ValidationResult validate_native_project_paths(
      const NativeProject &project,
      const std::filesystem::path &projectRoot,
      bool requireExistingSources = true,
      const vix::engine::native::NativeSourcePlatform *platform = nullptr,
      ConditionalInputAvailability conditional = ConditionalInputAvailability::selected_platform);

  [[nodiscard]] ValidationResult validate_native_build_paths(
      const NativeProject &project, const std::filesystem::path &projectRoot,
      const vix::engine::native::NativeSourcePlatform *platform = nullptr,
      ConditionalInputAvailability conditional = ConditionalInputAvailability::selected_platform);

  [[nodiscard]] ValidationResult validate_package_contract(const PackageContract &contract);
  [[nodiscard]] ValidationResult validate_package_contract_paths(
      const PackageContract &contract,
      const std::filesystem::path &packageRoot);
  [[nodiscard]] ValidationResult validate_native_export_mappings(
      const NativeProject &project, const PackageContract &contract);
  [[nodiscard]] ValidationResult validate_native_package(
      const NativeProject &project,
      const PackageContract &contract,
      const std::filesystem::path &packageRoot);

  [[nodiscard]] ValidationResult validate_lockfile(const Lockfile &lockfile);
} // namespace vix::cli::project::native

#endif // VIX_CLI_PROJECT_NATIVE_VALIDATION_HPP
