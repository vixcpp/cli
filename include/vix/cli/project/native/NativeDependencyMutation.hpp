/** @file NativeDependencyMutation.hpp
 *  Native dependency-command orchestration and coordinated project-state writes.
 */
#ifndef VIX_CLI_PROJECT_NATIVE_NATIVE_DEPENDENCY_MUTATION_HPP
#define VIX_CLI_PROJECT_NATIVE_NATIVE_DEPENDENCY_MUTATION_HPP

#include <filesystem>
#include <cstddef>
#include <system_error>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <vix/cli/project/native/MetadataAcquisition.hpp>
#include <vix/cli/project/native/TomlParser.hpp>

namespace vix::cli::project::native
{
  enum class ProjectStateTransactionCode
  {
    invalid_candidate,
    read_failure,
    temporary_write_failure,
    backup_failure,
    replacement_failure,
    rollback_failure
  };

  struct ProjectStateTransactionIssue
  {
    ProjectStateTransactionCode code{ProjectStateTransactionCode::replacement_failure};
    std::string path;
    std::string message;
  };

  struct ProjectStateTransactionResult
  {
    bool committed{false};
    std::vector<ProjectStateTransactionIssue> issues;
    [[nodiscard]] bool valid() const noexcept { return committed && issues.empty(); }
  };

  class ProjectStateFileOperations
  {
  public:
    virtual ~ProjectStateFileOperations() = default;
    [[nodiscard]] virtual bool is_directory(const std::filesystem::path &path,
      std::error_code &error) const = 0;
    [[nodiscard]] virtual bool exists(const std::filesystem::path &path,
      std::error_code &error) const = 0;
    [[nodiscard]] virtual bool write_complete(const std::filesystem::path &path,
      std::string_view bytes) = 0;
    virtual void rename(const std::filesystem::path &from, const std::filesystem::path &to,
      std::error_code &error) = 0;
    virtual void remove(const std::filesystem::path &path, std::error_code &error) = 0;
  };

  // Candidate bytes are fully serialized and validated before this class is
  // called. A missing lockText means the successful candidate has no lock.
  class NativeProjectStateTransaction final
  {
  public:
    explicit NativeProjectStateTransaction(std::filesystem::path projectRoot,
      ProjectStateFileOperations *fileOperations = nullptr);
    [[nodiscard]] ProjectStateTransactionResult commit(
      bool writeManifest,
      const std::optional<std::string> &manifestText,
      const std::optional<std::string> &lockText);
  private:
    std::filesystem::path root_;
    ProjectStateFileOperations *fileOperations_;
  };

  enum class NativeDependencyMutationCode
  {
    project_not_found,
    invalid_project,
    invalid_requirement,
    requirement_already_exists,
    requirement_not_found,
    metadata_failure,
    resolution_failure,
    lock_failure,
    persistence_failure
  };

  struct NativeDependencyMutationIssue
  {
    NativeDependencyMutationCode code{NativeDependencyMutationCode::invalid_project};
    std::string subject;
    std::string message;
    std::vector<std::string> notes;
    std::optional<PackageManifestIssue> manifestIssue;
    NativeDependencyMutationIssue() = default;
    NativeDependencyMutationIssue(NativeDependencyMutationCode errorCode, std::string issueSubject,
                                  std::string issueMessage, std::vector<std::string> issueNotes = {},
                                  std::optional<PackageManifestIssue> manifest = std::nullopt)
      : code(errorCode), subject(std::move(issueSubject)), message(std::move(issueMessage)),
        notes(std::move(issueNotes)), manifestIssue(std::move(manifest)) {}
  };

  enum class NativeDependencyMutationAction { none, added, already_added, removed, updated };

  struct NativeDependencyChange
  {
    std::string package;
    std::string before;
    std::string after;
  };

  struct NativeDependencyMutationResult
  {
    bool succeeded{false};
    std::vector<NativeDependencyMutationIssue> issues;
    NativeDependencyMutationAction action{NativeDependencyMutationAction::none};
    std::string alias;
    std::string packageName;
    std::string resolved;
    std::vector<std::string> exports;
    std::string associatedTarget;
    std::vector<NativeDependencyChange> changes;
    std::vector<std::string> warnings;
    std::size_t unchanged{0};
    [[nodiscard]] bool valid() const noexcept { return succeeded && issues.empty(); }
  };

  // Thin operation service: it mutates a candidate NativeProject in memory,
  // observes metadata and resolves the entire graph, then publishes state.
  // It never acquires package bytes or materializes packages.
  class NativeDependencyMutationService final
  {
  public:
    NativeDependencyMutationService(std::filesystem::path projectRoot,
      PackageMetadataSource &onlineMetadata,
      ProjectStateFileOperations *fileOperations = nullptr);
    [[nodiscard]] NativeDependencyMutationResult add(PackageRequirement requirement);
    [[nodiscard]] NativeDependencyMutationResult remove(std::string_view rootAlias);
    [[nodiscard]] NativeDependencyMutationResult remove_identity(const PackageIdentity &identity);
    [[nodiscard]] NativeDependencyMutationResult update();
  private:
    [[nodiscard]] NativeDependencyMutationResult resolve_and_commit(
      NativeProject candidate, bool writeManifest,
      std::optional<std::string> addedAlias = std::nullopt);
    [[nodiscard]] NativeDependencyMutationResult commit_empty(
      const NativeProject &original, NativeProject candidate);
    [[nodiscard]] NativeDependencyMutationResult prune_locked_and_commit(
      const NativeProject &original, NativeProject candidate, std::string_view removedAlias);
    std::filesystem::path root_;
    PackageMetadataSource &onlineMetadata_;
    ProjectStateFileOperations *fileOperations_;
  };
}

#endif
