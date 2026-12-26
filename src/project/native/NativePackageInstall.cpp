#include <vix/cli/project/native/NativePackageInstall.hpp>
#include "PackageVerificationMetrics.hpp"

#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/project/native/MetadataStorage.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <utility>

namespace vix::cli::project::native
{
  namespace fs = std::filesystem;
  namespace
  {
    void add_issue(NativePackageInstallResult &result, NativePackageInstallIssueCode code,
      std::string subject, std::string message)
    { result.issues.push_back({code, std::move(subject), std::move(message)}); }

    const char *lock_state_name(ProjectLockState state)
    {
      switch (state)
      {
        case ProjectLockState::not_required: return "not_required";
        case ProjectLockState::missing: return "missing";
        case ProjectLockState::current: return "current";
        case ProjectLockState::stale: return "stale";
        case ProjectLockState::invalid: return "invalid";
        case ProjectLockState::unnecessary: return "unnecessary";
      }
      return "invalid";
    }

    std::optional<Lockfile> read_lock(const fs::path &path, std::string &diagnostic)
    {
      if (!fs::exists(path)) return std::nullopt;
      auto parsed = parse_lockfile_file(path);
      if (!parsed.valid())
      {
        diagnostic = parsed.issues.empty() ? "lockfile could not be parsed" : parsed.issues.front().message;
        return std::nullopt;
      }
      return std::move(*parsed.value);
    }

    std::optional<std::string> read_snapshot(const fs::path &path)
    {
      std::ifstream input(path, std::ios::binary);
      if (!input) return std::nullopt;
      std::string bytes{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
      if (input.bad()) return std::nullopt;
      return bytes;
    }

  } // namespace

  NativePackageInstallParseResult parse_native_install_arguments(
    const std::vector<std::string> &arguments)
  {
    bool offline = false;
    for (const auto &argument : arguments)
    {
      if (argument == "--offline" && !offline)
      {
        offline = true;
        continue;
      }
      return {false, false, "usage: vix install [--offline] (package selection belongs to vix add)"};
    }
    return {true, offline, {}};
  }

  NativePackageInstallResult install_native_project_packages(
    const fs::path &projectRoot, AcquisitionMode mode, const RegistryDirectory &registries,
    RegistryPackageContentSource &registrySource, GitPackageContentSource &gitSource,
    FilesystemPackageContentStore &store, const fs::path &materializationRoot,
    FilesystemPackageContentStore::VerificationSession *verificationSession,
    const NativeProject *expectedProject, const Lockfile *expectedLock)
  {
    FilesystemPackageContentStore::VerificationSession localSession{store};
    auto &session = verificationSession ? *verificationSession : localSession;
    NativePackageInstallResult result;
    const auto manifestPath = projectRoot / "vix.toml";
    if (!fs::is_regular_file(manifestPath))
    {
      add_issue(result, NativePackageInstallIssueCode::project_not_found, manifestPath.string(),
        "native project is required (vix.toml not found)");
      return result;
    }
    const auto manifestBefore = read_snapshot(manifestPath);
    if (!manifestBefore)
    {
      add_issue(result, NativePackageInstallIssueCode::invalid_project, manifestPath.string(),
        "vix.toml could not be read consistently");
      return result;
    }
    const auto project = [&]()
    {
      VIX_P10P_TIMER(manifestLockNs);
      return parse_native_manifest_file(manifestPath);
    }();
    if (!project.valid())
    {
      add_issue(result, NativePackageInstallIssueCode::invalid_project, manifestPath.string(),
        project.issues.empty() ? "vix.toml is invalid" : project.issues.front().message);
      return result;
    }

    const auto lockPath = projectRoot / "vix.lock";
    const auto lockBefore = read_snapshot(lockPath);
    std::string lockDiagnostic;
    std::optional<Lockfile> lock;
    if (fs::exists(lockPath))
    {
      VIX_P10P_TIMER(manifestLockNs);
      lock = read_lock(lockPath, lockDiagnostic);
    }
    if (fs::exists(lockPath) && !lock)
    {
      add_issue(result, NativePackageInstallIssueCode::lock_invalid, lockPath.string(),
        lockDiagnostic.empty() ? "vix.lock is invalid" : lockDiagnostic);
      return result;
    }

    const auto status = evaluate_project_lock_state(*project.value, lock);
    if (status.state == ProjectLockState::not_required) return result;
    if (status.state != ProjectLockState::current)
    {
      const auto code = status.state == ProjectLockState::missing ? NativePackageInstallIssueCode::lock_missing :
        status.state == ProjectLockState::stale ? NativePackageInstallIssueCode::lock_stale :
        status.state == ProjectLockState::unnecessary ? NativePackageInstallIssueCode::lock_unnecessary :
        NativePackageInstallIssueCode::lock_invalid;
      const std::string detail = status.issues.empty() ? std::string{} : ": " + status.issues.front().message;
      add_issue(result, code, lockPath.string(),
        std::string{"install requires a valid current lock; lock state is "} + lock_state_name(status.state) + detail);
      return result;
    }

    if (expectedProject && expectedLock)
    {
      const auto originalManifest = serialize_native_manifest(*expectedProject);
      const auto currentManifest = serialize_native_manifest(*project.value);
      const auto originalLock = serialize_lockfile(*expectedLock);
      const auto currentLock = serialize_lockfile(*lock);
      if (!originalManifest.valid() || !currentManifest.valid() || !originalLock.valid() ||
          !currentLock.valid() || originalManifest.text != currentManifest.text ||
          originalLock.text != currentLock.text)
      {
        add_issue(result, NativePackageInstallIssueCode::lock_stale, lockPath.string(),
          "vix.toml or vix.lock changed during native package preparation");
        return result;
      }
    }

    const auto metadataPath = default_metadata_state_path();
    if (!metadataPath.empty())
    {
      FilesystemMetadataStorage trusted{metadataPath};
      for (const auto &node : lock->nodes)
        if (const auto *registry = std::get_if<RegistryLockNode>(&node))
        {
          auto state = trusted.load(registry->identity.registry);
          if (!state.valid())
          {
            add_issue(result, NativePackageInstallIssueCode::runtime_configuration_failed,
              registry->identity.registry, "trusted Registry state could not be read");
            return result;
          }
          std::string version = std::to_string(registry->version.major) + "." +
            std::to_string(registry->version.minor) + "." + std::to_string(registry->version.patch);
          if (registry->version.prerelease) version += "-" + *registry->version.prerelease;
          const auto identity = registry->identity.publisher + "/" + registry->identity.name + "@" + version;
          if (state.state && std::binary_search(state.state->revokedVersions.begin(),
                state.state->revokedVersions.end(), identity))
          {
            std::string message = "package version has been revoked\nregistry: " +
              registry->identity.registry;
            const auto reason = std::lower_bound(state.state->revocationReasons.begin(),
              state.state->revocationReasons.end(), identity,
              [](const auto &entry, const std::string &value) { return entry.first < value; });
            if (reason != state.state->revocationReasons.end() && reason->first == identity)
            {
              message += "\nreason: ";
              for (const char byte : reason->second)
              {
                if (byte == '\n') message += "\\n";
                else if (byte == '\r') message += "\\r";
                else message += byte;
              }
            }
            add_issue(result, NativePackageInstallIssueCode::content_acquisition_failed,
              identity, std::move(message));
            return result;
          }
        }
    }

    auto acquired = acquire_locked_package_content(*lock, mode, registries, registrySource, gitSource, session);
    if (!acquired.valid())
    {
      const auto &failure = acquired.issues.front();
      std::string message = failure.message;
      if (!failure.nodeIds.empty())
      {
        message += " (locked node";
        if (failure.nodeIds.size() != 1) message += 's';
        message += ": ";
        for (std::size_t index = 0; index < failure.nodeIds.size(); ++index)
        {
          if (index != 0) message += ", ";
          message += failure.nodeIds[index];
        }
        message += ')';
      }
      const bool corruptCachedContent = std::any_of(failure.contentIssues.begin(), failure.contentIssues.end(),
        [](const auto &issue) { return issue.code == PackageContentIssueCode::package_content_store_corrupt; });
      const auto code = failure.code == PackageContentAcquisitionIssueCode::offline_package_content_unavailable
          ? NativePackageInstallIssueCode::offline_content_missing
          : corruptCachedContent ? NativePackageInstallIssueCode::corrupt_cached_content
          : NativePackageInstallIssueCode::content_acquisition_failed;
      if (corruptCachedContent)
        message = "cached package content is corrupt: " + message;
      add_issue(result, code,
        failure.digest.empty() ? lockPath.string() : failure.digest, std::move(message));
      return result;
    }

    const auto state_changed = [&]()
    {
      return read_snapshot(manifestPath) != manifestBefore || read_snapshot(lockPath) != lockBefore;
    };
    if (state_changed())
    {
      add_issue(result, NativePackageInstallIssueCode::lock_stale, lockPath.string(),
        "vix.toml or vix.lock changed during native package preparation");
      return result;
    }

    const auto plan = [&]()
    {
      VIX_P10P_TIMER(planNs);
      return required_package_content(*lock);
    }();
    if (!plan.valid())
    {
      add_issue(result, NativePackageInstallIssueCode::lock_invalid, lockPath.string(),
        "could not derive content plan from valid lock");
      return result;
    }
    // Materialization starts only after the complete lock content plan has
    // been verified/admitted in P10P.
    for (const auto &required : plan.required)
    {
      auto materialized = materialize_package_content(required.id, session, materializationRoot);
      if (!materialized.valid())
      {
        const auto message = materialized.issues.empty() ? "package materialization failed" :
          materialized.issues.front().message;
        std::string packageMessage = message;
        if (!required.nodeIds.empty()) packageMessage += " (locked node: " + required.nodeIds.front() + ')';
        add_issue(result, NativePackageInstallIssueCode::materialization_failed,
          required.id.digest(), std::move(packageMessage));
        return result;
      }
      result.materializations.push_back(std::move(materialized));
    }
    result.content = std::move(acquired.entries);
    if (state_changed())
    {
      add_issue(result, NativePackageInstallIssueCode::lock_stale, lockPath.string(),
        "vix.toml or vix.lock changed during native package preparation");
    }
    return result;
  }

} // namespace vix::cli::project::native
