/** @file TomlParser.hpp
 *  Strict versioned native project and format-1 package artifact readers.
 *  This interface intentionally contains no third-party TOML types.
 */
#ifndef VIX_CLI_PROJECT_NATIVE_TOML_PARSER_HPP
#define VIX_CLI_PROJECT_NATIVE_TOML_PARSER_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <vix/cli/project/native/Models.hpp>
#include <vix/cli/project/native/Validation.hpp>

namespace vix::cli::project::native
{
  using vix::engine::native::ParseErrorCode;
  using vix::engine::native::ParseIssue;
  using vix::engine::native::ParseResult;
  [[nodiscard]] ParseResult<NativeProject> parse_native_manifest_text(
      std::string_view text, std::string_view source = "<text>");
  [[nodiscard]] ParseResult<NativeProject> parse_native_manifest_file(const std::filesystem::path &path);
  using vix::engine::native::to_string;

  enum class NativeProjectMutationErrorCode
  {
    invalid_project,
    duplicate_requirement_alias,
    requirement_not_found
  };

  struct NativeProjectMutationIssue
  {
    NativeProjectMutationErrorCode code{NativeProjectMutationErrorCode::invalid_project};
    std::string subject;
    std::string message;
  };

  struct NativeProjectMutationResult
  {
    std::vector<NativeProjectMutationIssue> issues;
    [[nodiscard]] bool valid() const noexcept { return issues.empty(); }
  };

  struct NativeManifestSerializationResult
  {
    std::optional<std::string> text;
    std::vector<ValidationIssue> issues;
    [[nodiscard]] bool valid() const noexcept { return text.has_value() && issues.empty(); }
  };

  using PackageContractSerializationResult = NativeManifestSerializationResult;

  struct NativeManifestWriteResult
  {
    bool written{false};
    std::string diagnostic;
    [[nodiscard]] bool valid() const noexcept { return written && diagnostic.empty(); }
  };

  // CLI spelling follows the native requirement discriminator names:
  // "exact=1.2.3" or "compatible=1.2.3". The semver value is parsed by the
  // same strict semantic parser used by vix.toml.
  [[nodiscard]] ParseResult<VersionRequirement> parse_version_requirement_constraint(
    std::string_view constraint, std::string_view source = "<constraint>");

  [[nodiscard]] NativeManifestSerializationResult serialize_native_manifest(const NativeProject &project);
  [[nodiscard]] NativeProjectMutationResult add_root_package_requirement(
    NativeProject &project, PackageRequirement requirement);
  [[nodiscard]] NativeProjectMutationResult remove_root_package_requirement(
    NativeProject &project, std::string_view alias);
  [[nodiscard]] NativeProjectMutationResult replace_root_package_requirement(
    NativeProject &project, std::string_view alias, PackageRequirement replacement);
  [[nodiscard]] NativeManifestWriteResult write_native_manifest_atomic(
    const std::filesystem::path &path, const NativeProject &project);

  [[nodiscard]] ParseResult<PackageContract> parse_package_contract_text(
      std::string_view text, std::string_view source = "<text>");
  [[nodiscard]] ParseResult<PackageContract> parse_package_contract_file(const std::filesystem::path &path);
  [[nodiscard]] PackageContractSerializationResult serialize_package_contract_text(
      const PackageContract &contract);

  [[nodiscard]] ParseResult<Lockfile> parse_lockfile_text(
      std::string_view text, std::string_view source = "<text>");
  [[nodiscard]] ParseResult<Lockfile> parse_lockfile_file(const std::filesystem::path &path);

  // Semantic validation remains explicit and is performed by the P10A APIs:
  // validate_native_project, validate_package_contract, and validate_lockfile.
} // namespace vix::cli::project::native

#endif // VIX_CLI_PROJECT_NATIVE_TOML_PARSER_HPP
