#include <vix/cli/project/native/NativeDependencyMutation.hpp>

#include <vix/cli/project/native/Resolver.hpp>
#include <vix/cli/project/native/ProjectLockState.hpp>
#include <vix/cli/util/ProjectMutation.hpp>
#include <vix/cli/project/native/Validation.hpp>
#include "ManifestComments.hpp"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <set>
#include <system_error>
#include <type_traits>
#include <utility>

namespace vix::cli::project::native
{
  namespace fs = std::filesystem;
  namespace
  {
    std::atomic<unsigned long long> transactionCounter{0};

    ProjectStateTransactionIssue transaction_issue(ProjectStateTransactionCode code,
      const fs::path &path, std::string message)
    {
      return {code, path.string(), std::move(message)};
    }

    class FilesystemProjectStateFileOperations final : public ProjectStateFileOperations
    {
    public:
      bool is_directory(const fs::path &path, std::error_code &error) const override
      { return fs::is_directory(path, error); }
      bool exists(const fs::path &path, std::error_code &error) const override
      { return fs::exists(path, error); }
      bool write_complete(const fs::path &path, std::string_view bytes) override
      {
        std::ofstream output(path, std::ios::binary | std::ios::trunc);
        if (!output)
          return false;
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        output.flush();
        if (!output)
          return false;
        output.close();
        return !output.fail();
      }
      void rename(const fs::path &from, const fs::path &to, std::error_code &error) override
      { fs::rename(from, to, error); }
      void remove(const fs::path &path, std::error_code &error) override
      { fs::remove(path, error); }
    };

    NativeDependencyMutationResult mutation_failure(NativeDependencyMutationCode code,
      std::string subject, std::string message)
    {
      NativeDependencyMutationResult result;
      result.issues.push_back({code, std::move(subject), std::move(message), {}});
      return result;
    }

    std::string version_text(const Version &version)
    {
      std::string text = std::to_string(version.major) + "." +
        std::to_string(version.minor) + "." + std::to_string(version.patch);
      if (version.prerelease) text += "-" + *version.prerelease;
      return text;
    }

    std::string node_key(const LockNode &node)
    {
      if (const auto *registry = std::get_if<RegistryLockNode>(&node))
        return "registry:" + registry->identity.registry + "/" +
          registry->identity.publisher + "/" + registry->identity.name;
      return "git:" + std::get<GitLockNode>(node).normalizedRepository;
    }

    std::string node_name(const LockNode &node)
    {
      if (const auto *registry = std::get_if<RegistryLockNode>(&node))
        return registry->identity.publisher + "/" + registry->identity.name;
      const auto &repository = std::get<GitLockNode>(node).normalizedRepository;
      const auto last = repository.find_last_of("/:");
      return "git-" + repository.substr(last == std::string::npos ? 0 : last + 1);
    }

    std::string node_revision(const LockNode &node)
    {
      if (const auto *registry = std::get_if<RegistryLockNode>(&node))
        return version_text(registry->version);
      return std::get<GitLockNode>(node).commit;
    }

    bool same_requirement(const PackageRequirement &left, const PackageRequirement &right)
    {
      if (left.alias != right.alias || left.source.index() != right.source.index()) return false;
      if (const auto *a = std::get_if<RegistryRequirement>(&left.source))
      {
        const auto &b = std::get<RegistryRequirement>(right.source);
        if (a->identity != b.identity || a->version.index() != b.version.index()) return false;
        return std::visit([](const auto &x, const auto &y)
        {
          using X = std::decay_t<decltype(x)>;
          using Y = std::decay_t<decltype(y)>;
          if constexpr (std::is_same_v<X, Y>) return x.version == y.version;
          else return false;
        }, a->version, b.version);
      }
      const auto &a = std::get<GitRequirement>(left.source);
      const auto &b = std::get<GitRequirement>(right.source);
      if (a.normalizedRepository != b.normalizedRepository || a.repositoryRoot != b.repositoryRoot ||
          a.revision.index() != b.revision.index()) return false;
      return std::visit([](const auto &x, const auto &y)
      {
        using X = std::decay_t<decltype(x)>;
        using Y = std::decay_t<decltype(y)>;
        if constexpr (std::is_same_v<X, Y>) return x.value == y.value;
        else return false;
      }, a.revision, b.revision);
    }

    std::string package_name(const PackageRequirement &requirement)
    {
      if (const auto *registry = std::get_if<RegistryRequirement>(&requirement.source))
        return registry->identity.publisher + "/" + registry->identity.name;
      const auto &repository = std::get<GitRequirement>(requirement.source).normalizedRepository;
      const auto last = repository.find_last_of("/:");
      auto name = repository.substr(last == std::string::npos ? 0 : last + 1);
      if (name.ends_with(".git")) name.resize(name.size() - 4);
      return name.empty() ? requirement.alias : name;
    }

    const LockNode *node_for_id(const Lockfile &lock, std::string_view id)
    {
      const auto found = std::find_if(lock.nodes.begin(), lock.nodes.end(), [&](const LockNode &node)
        { return std::visit([&](const auto &value) { return value.id == id; }, node); });
      return found == lock.nodes.end() ? nullptr : &*found;
    }

    void describe_lock_changes(NativeDependencyMutationResult &result,
      const std::optional<Lockfile> &before, const Lockfile &after)
    {
      for (const auto &node : after.nodes)
      {
        const auto key = node_key(node);
        const LockNode *old = nullptr;
        if (before)
          for (const auto &candidate : before->nodes)
            if (node_key(candidate) == key) { old = &candidate; break; }
        const auto revision = node_revision(node);
        if (old && node_revision(*old) == revision)
          ++result.unchanged;
        else
          result.changes.push_back({node_name(node), old ? node_revision(*old) : std::string{}, revision});
      }
      if (before)
        for (const auto &node : before->nodes)
          if (std::none_of(after.nodes.begin(), after.nodes.end(), [&](const LockNode &candidate)
              { return node_key(candidate) == node_key(node); }))
            result.changes.push_back({node_name(node), node_revision(node), {}});
    }

    void detach_package_uses(NativeProject &project, std::string_view alias)
    {
      for (auto &target : project.targets)
        std::erase_if(target.packageUses, [&](const PackageTargetUse &use)
          { return use.requirementAlias == alias; });
    }

    std::optional<std::string> snapshot_project_file(const fs::path &path)
    {
      if (!fs::exists(path)) return std::nullopt;
      if (!fs::is_regular_file(path) || fs::file_size(path) > 16 * 1024 * 1024)
        throw std::runtime_error("project state is not a bounded regular file");
      std::ifstream input(path, std::ios::binary);
      std::string bytes;
      char buffer[4096];
      while (input.read(buffer, sizeof(buffer)) || input.gcount())
      {
        if (static_cast<std::size_t>(input.gcount()) > 16 * 1024 * 1024 - bytes.size())
          throw std::runtime_error("project state grew beyond the transaction limit");
        bytes.append(buffer, static_cast<std::size_t>(input.gcount()));
      }
      if (!input.eof()) throw std::runtime_error("could not read project state");
      return bytes;
    }
  }

  NativeProjectStateTransaction::NativeProjectStateTransaction(fs::path projectRoot,
    ProjectStateFileOperations *fileOperations)
    : root_(std::move(projectRoot)), fileOperations_(fileOperations)
  {}

  ProjectStateTransactionResult NativeProjectStateTransaction::commit(
    bool writeManifest, const std::optional<std::string> &manifestText,
    const std::optional<std::string> &lockText)
  {
    ProjectStateTransactionResult result;
    FilesystemProjectStateFileOperations filesystemOperations;
    auto &operations = fileOperations_ ? *fileOperations_ :
      static_cast<ProjectStateFileOperations &>(filesystemOperations);
    const auto manifestPath = root_ / "vix.toml";
    const auto lockPath = root_ / "vix.lock";
    if ((writeManifest && !manifestText) || (manifestText && !writeManifest))
    {
      result.issues.push_back(transaction_issue(ProjectStateTransactionCode::invalid_candidate,
        manifestPath, "manifest publication requires exactly one validated candidate text"));
      return result;
    }

    if (!fileOperations_)
    {
      util::ProjectMutationTransaction transaction(root_);
      std::string error;
      const bool stagedManifest =
          !writeManifest || transaction.stage_write(manifestPath, *manifestText, error);
      const bool stagedLock =
          stagedManifest && (lockText ? transaction.stage_write(lockPath, *lockText, error)
                                      : transaction.stage_delete(lockPath, error));
      if (stagedLock && transaction.commit(error))
      {
        result.committed = true;
        return result;
      }
      result.issues.push_back(
          transaction_issue(ProjectStateTransactionCode::replacement_failure, root_,
                            error.empty() ? "project state publication failed" : error));
      return result;
    }

    std::error_code ec;
    if (!operations.is_directory(root_, ec) || ec)
    {
      result.issues.push_back(transaction_issue(ProjectStateTransactionCode::read_failure,
        root_, "project root is unavailable"));
      return result;
    }

    const auto token = ".vix-state-" + std::to_string(transactionCounter.fetch_add(1));
    const auto manifestTemp = root_ / ("vix.toml" + token + ".tmp");
    const auto lockTemp = root_ / ("vix.lock" + token + ".tmp");
    const auto manifestBackup = root_ / ("vix.toml" + token + ".bak");
    const auto lockBackup = root_ / ("vix.lock" + token + ".bak");
    bool manifestHadOld = false;
    bool lockHadOld = false;
    bool manifestBacked = false;
    bool lockBacked = false;
    bool manifestInstalled = false;
    bool lockInstalled = false;

    auto cleanup_temp = [&]
    {
      std::error_code ignored;
      operations.remove(manifestTemp, ignored);
      ignored.clear();
      operations.remove(lockTemp, ignored);
    };
    auto rollback = [&]() -> bool
    {
      bool restored = true;
      std::error_code rollbackError;
      if (manifestInstalled)
      {
        operations.remove(manifestPath, rollbackError);
        if (rollbackError) restored = false;
      }
      rollbackError.clear();
      if (lockInstalled)
      {
        operations.remove(lockPath, rollbackError);
        if (rollbackError) restored = false;
      }
      rollbackError.clear();
      if (manifestBacked)
      {
        operations.rename(manifestBackup, manifestPath, rollbackError);
        if (rollbackError) restored = false;
      }
      rollbackError.clear();
      if (lockBacked)
      {
        operations.rename(lockBackup, lockPath, rollbackError);
        if (rollbackError) restored = false;
      }
      cleanup_temp();
      return restored;
    };

    if (writeManifest && !operations.write_complete(manifestTemp, *manifestText))
    {
      cleanup_temp();
      result.issues.push_back(transaction_issue(ProjectStateTransactionCode::temporary_write_failure,
        manifestTemp, "could not write complete temporary manifest"));
      return result;
    }
    if (lockText && !operations.write_complete(lockTemp, *lockText))
    {
      cleanup_temp();
      result.issues.push_back(transaction_issue(ProjectStateTransactionCode::temporary_write_failure,
        lockTemp, "could not write complete temporary lockfile"));
      return result;
    }

    ec.clear();
    manifestHadOld = writeManifest && operations.exists(manifestPath, ec);
    if (ec)
    {
      cleanup_temp();
      result.issues.push_back(transaction_issue(ProjectStateTransactionCode::read_failure,
        manifestPath, "could not inspect existing manifest"));
      return result;
    }
    ec.clear();
    lockHadOld = operations.exists(lockPath, ec);
    if (ec)
    {
      cleanup_temp();
      result.issues.push_back(transaction_issue(ProjectStateTransactionCode::read_failure,
        lockPath, "could not inspect existing lockfile"));
      return result;
    }
    if (manifestHadOld)
    {
      operations.rename(manifestPath, manifestBackup, ec);
      if (ec)
      {
        cleanup_temp();
        result.issues.push_back(transaction_issue(ProjectStateTransactionCode::backup_failure,
          manifestPath, "could not preserve existing manifest"));
        return result;
      }
      manifestBacked = true;
    }
    if (lockHadOld)
    {
      operations.rename(lockPath, lockBackup, ec);
      if (ec)
      {
        const bool restored = rollback();
        result.issues.push_back(transaction_issue(restored ? ProjectStateTransactionCode::backup_failure :
          ProjectStateTransactionCode::rollback_failure, lockPath,
          restored ? "could not preserve existing lockfile" : "could not preserve lockfile and rollback failed"));
        return result;
      }
      lockBacked = true;
    }

    if (writeManifest)
    {
      operations.rename(manifestTemp, manifestPath, ec);
      if (ec)
      {
        const bool restored = rollback();
        result.issues.push_back(transaction_issue(restored ? ProjectStateTransactionCode::replacement_failure :
          ProjectStateTransactionCode::rollback_failure, manifestPath,
          restored ? "could not publish candidate manifest" : "manifest publication failed and rollback failed"));
        return result;
      }
      manifestInstalled = true;
    }
    if (lockText)
    {
      operations.rename(lockTemp, lockPath, ec);
      if (ec)
      {
        const bool restored = rollback();
        result.issues.push_back(transaction_issue(restored ? ProjectStateTransactionCode::replacement_failure :
          ProjectStateTransactionCode::rollback_failure, lockPath,
          restored ? "could not publish candidate lockfile" : "lockfile publication failed and rollback failed"));
        return result;
      }
      lockInstalled = true;
    }

    // Removing the previous lock is part of the no-lock candidate, not best-
    // effort backup cleanup. Do it while the old manifest backup is still
    // available so a failed removal can restore both original files.
    if (!lockText && lockBacked)
    {
      operations.remove(lockBackup, ec);
      if (ec)
      {
        const bool restored = rollback();
        result.issues.push_back(transaction_issue(restored ? ProjectStateTransactionCode::replacement_failure :
          ProjectStateTransactionCode::rollback_failure, lockPath,
          restored ? "could not remove previous lockfile" : "lockfile removal failed and rollback failed"));
        return result;
      }
      lockBacked = false;
    }

    ec.clear();
    if (manifestBacked) operations.remove(manifestBackup, ec);
    ec.clear();
    if (lockBacked) operations.remove(lockBackup, ec);
    cleanup_temp();
    result.committed = true;
    return result;
  }

  NativeDependencyMutationService::NativeDependencyMutationService(fs::path projectRoot,
    PackageMetadataSource &onlineMetadata, ProjectStateFileOperations *fileOperations)
    : root_(std::move(projectRoot)), onlineMetadata_(onlineMetadata), fileOperations_(fileOperations)
  {}

  NativeDependencyMutationResult NativeDependencyMutationService::add(PackageRequirement requirement)
  {
    util::ProjectMutationLock operation(root_);
    if (!operation.acquired())
      return mutation_failure(NativeDependencyMutationCode::persistence_failure, root_.string(),
                              operation.error());
    const auto manifestPath = root_ / "vix.toml";
    auto parsed = parse_native_manifest_file(manifestPath);
    if (!parsed.valid())
      return mutation_failure(fs::exists(manifestPath) ? NativeDependencyMutationCode::invalid_project :
        NativeDependencyMutationCode::project_not_found, manifestPath.string(),
        parsed.issues.empty() ? "native project manifest is unavailable" : parsed.issues.front().message);
    auto candidate = *parsed.value;
    const auto alias = requirement.alias;
    const auto existing = std::find_if(candidate.packages.begin(), candidate.packages.end(),
      [&](const PackageRequirement &item) { return item.alias == alias; });
    if (existing != candidate.packages.end())
    {
      if (!same_requirement(*existing, requirement))
        return mutation_failure(NativeDependencyMutationCode::requirement_already_exists, alias,
          "package alias conflict: this alias names a different requirement");
      NativeDependencyMutationResult result;
      result.succeeded = true;
      result.action = NativeDependencyMutationAction::already_added;
      result.alias = alias;
      result.packageName = package_name(requirement);
      const auto lock = parse_lockfile_file(root_ / "vix.lock");
      if (lock.valid())
      {
        const auto root = std::find_if(lock.value->roots.begin(), lock.value->roots.end(),
          [&](const auto &item) { return item.alias == alias; });
        if (root != lock.value->roots.end())
          if (const auto *node = node_for_id(*lock.value, root->node))
            result.resolved = node_revision(*node);
      }
      if (result.resolved.empty())
      {
        if (const auto *registry = std::get_if<RegistryRequirement>(&requirement.source))
          result.resolved = version_text(std::visit([](const auto &value) -> const Version &
            { return value.version; }, registry->version));
        else
          result.resolved = std::visit([](const auto &value) { return value.value; },
            std::get<GitRequirement>(requirement.source).revision);
      }
      return result;
    }
    const auto mutation = add_root_package_requirement(candidate, std::move(requirement));
    if (!mutation.valid())
      return mutation_failure(mutation.issues.front().code == NativeProjectMutationErrorCode::duplicate_requirement_alias
        ? NativeDependencyMutationCode::requirement_already_exists : NativeDependencyMutationCode::invalid_requirement,
        mutation.issues.front().subject, mutation.issues.front().message);
    const auto displayName = package_name(candidate.packages.back());
    auto result = resolve_and_commit(std::move(candidate), true, alias);
    if (result.valid()) result.packageName = displayName;
    return result;
  }

  NativeDependencyMutationResult NativeDependencyMutationService::remove(std::string_view rootAlias)
  {
    util::ProjectMutationLock operation(root_);
    if (!operation.acquired())
      return mutation_failure(NativeDependencyMutationCode::persistence_failure, root_.string(),
                              operation.error());
    const auto manifestPath = root_ / "vix.toml";
    auto parsed = parse_native_manifest_file(manifestPath);
    if (!parsed.valid())
      return mutation_failure(fs::exists(manifestPath) ? NativeDependencyMutationCode::invalid_project :
        NativeDependencyMutationCode::project_not_found, manifestPath.string(),
        parsed.issues.empty() ? "native project manifest is unavailable" : parsed.issues.front().message);
    auto candidate = *parsed.value;
    const auto removed = std::find_if(candidate.packages.begin(), candidate.packages.end(),
      [&](const PackageRequirement &item) { return item.alias == rootAlias; });
    const auto displayName = removed == candidate.packages.end() ? std::string{rootAlias} : package_name(*removed);
    detach_package_uses(candidate, rootAlias);
    const auto mutation = remove_root_package_requirement(candidate, rootAlias);
    if (!mutation.valid())
      return mutation_failure(mutation.issues.front().code == NativeProjectMutationErrorCode::requirement_not_found
        ? NativeDependencyMutationCode::requirement_not_found : NativeDependencyMutationCode::invalid_project,
        mutation.issues.front().subject, mutation.issues.front().message);
    NativeDependencyMutationResult result;
    if (candidate.packages.empty())
      result = commit_empty(*parsed.value, std::move(candidate));
    else
      result = prune_locked_and_commit(*parsed.value, std::move(candidate), rootAlias);
    if (result.valid()) { result.action = NativeDependencyMutationAction::removed; result.alias = std::string{rootAlias}; result.packageName = displayName; }
    return result;
  }

  NativeDependencyMutationResult NativeDependencyMutationService::remove_identity(const PackageIdentity &identity)
  {
    util::ProjectMutationLock operation(root_);
    if (!operation.acquired())
      return mutation_failure(NativeDependencyMutationCode::persistence_failure, root_.string(),
                              operation.error());
    const auto manifestPath = root_ / "vix.toml";
    auto parsed = parse_native_manifest_file(manifestPath);
    if (!parsed.valid())
      return mutation_failure(fs::exists(manifestPath) ? NativeDependencyMutationCode::invalid_project :
        NativeDependencyMutationCode::project_not_found, manifestPath.string(),
        parsed.issues.empty() ? "native project manifest is unavailable" : parsed.issues.front().message);
    const auto found = std::find_if(parsed.value->packages.begin(), parsed.value->packages.end(),
      [&](const PackageRequirement &requirement)
      {
        if (const auto *registry = std::get_if<RegistryRequirement>(&requirement.source))
        {
          const auto *requested = std::get_if<RegistryPackageIdentity>(&identity);
          return requested && registry->identity == *requested;
        }
        const auto &git = std::get<GitRequirement>(requirement.source);
        const auto *requested = std::get_if<GitPackageIdentity>(&identity);
        return requested && git.normalizedRepository == requested->normalizedRepository &&
          git.repositoryRoot == requested->repositoryRoot;
      });
    if (found == parsed.value->packages.end())
      return mutation_failure(NativeDependencyMutationCode::requirement_not_found, "root requirement",
        "the requested package identity is not a root requirement");
    const auto alias = found->alias;
    const auto displayName = package_name(*found);
    auto candidate = *parsed.value;
    detach_package_uses(candidate, alias);
    const auto mutation = remove_root_package_requirement(candidate, alias);
    if (!mutation.valid())
      return mutation_failure(NativeDependencyMutationCode::invalid_requirement, "root requirement",
                              mutation.issues.front().message);
    NativeDependencyMutationResult result;
    if (candidate.packages.empty())
      result = commit_empty(*parsed.value, std::move(candidate));
    else
      result = prune_locked_and_commit(*parsed.value, std::move(candidate), alias);
    if (result.valid()) { result.action = NativeDependencyMutationAction::removed; result.alias = alias; result.packageName = displayName; }
    return result;
  }

  NativeDependencyMutationResult NativeDependencyMutationService::update()
  {
    util::ProjectMutationLock operation(root_);
    if (!operation.acquired())
      return mutation_failure(NativeDependencyMutationCode::persistence_failure, root_.string(),
                              operation.error());
    const auto manifestPath = root_ / "vix.toml";
    auto parsed = parse_native_manifest_file(manifestPath);
    if (!parsed.valid())
      return mutation_failure(fs::exists(manifestPath) ? NativeDependencyMutationCode::invalid_project :
        NativeDependencyMutationCode::project_not_found, manifestPath.string(),
        parsed.issues.empty() ? "native project manifest is unavailable" : parsed.issues.front().message);
    if (parsed.value->packages.empty())
    {
      NativeProjectStateTransaction transaction{root_, fileOperations_};
      const auto persisted = transaction.commit(false, std::nullopt, std::nullopt);
      if (!persisted.valid())
        return mutation_failure(NativeDependencyMutationCode::persistence_failure, "vix.lock",
          persisted.issues.empty() ? "could not remove stale lockfile" : persisted.issues.front().message);
      NativeDependencyMutationResult result;
      result.succeeded = true;
      result.action = NativeDependencyMutationAction::updated;
      return result;
    }
    return resolve_and_commit(std::move(*parsed.value), false);
  }

  NativeDependencyMutationResult NativeDependencyMutationService::resolve_and_commit(
    NativeProject candidate, bool writeManifest, std::optional<std::string> addedAlias)
  {
    const auto validation = validate_native_project(candidate);
    if (!validation.valid())
      return mutation_failure(NativeDependencyMutationCode::invalid_project,
        validation.issues.front().subject, validation.issues.front().message);
    // The project lock serializes Vix writers, but an editor need not take it.
    // Snapshot both publication inputs before potentially slow metadata acquisition.
    std::optional<std::string> originalManifest, originalLock;
    try
    {
      originalManifest = snapshot_project_file(root_ / "vix.toml");
      originalLock = snapshot_project_file(root_ / "vix.lock");
    }
    catch (const std::exception &error)
    {
      return mutation_failure(NativeDependencyMutationCode::persistence_failure, "project state",
                              error.what());
    }
    const auto metadata = acquire_resolution_catalog(candidate.packages, onlineMetadata_);
    if (!metadata.valid())
    {
      auto failure = mutation_failure(NativeDependencyMutationCode::metadata_failure,
        metadata.issues.empty() ? "metadata" : metadata.issues.front().subject,
        metadata.issues.empty() ? "online metadata acquisition failed" : metadata.issues.front().message);
      if (!metadata.issues.empty())
        failure.issues.front().manifestIssue = metadata.issues.front().manifestIssue;
      return failure;
    }
    const auto graph = resolve_packages(candidate.packages, *metadata.catalog);
    if (!graph.valid())
    {
      if (graph.issues.empty())
        return mutation_failure(NativeDependencyMutationCode::resolution_failure,
          "dependencies", "dependency resolution failed");
      const auto &cause = graph.issues.front();
      NativeDependencyMutationIssue finding{NativeDependencyMutationCode::resolution_failure,
        cause.identity, cause.message, {}};
      const std::string_view identity = cause.identity;
      if (identity.starts_with("registry:") &&
          (cause.code == ResolverErrorCode::no_candidate ||
           cause.code == ResolverErrorCode::constraint_conflict))
      {
        const auto rest = identity.substr(9);
        const auto first = rest.find('/');
        const auto second = first == rest.npos ? rest.npos : rest.find('/', first + 1);
        if (first != rest.npos && second != rest.npos)
        {
          RegistryPackageIdentity package{std::string(rest.substr(0, first)),
            std::string(rest.substr(first + 1, second - first - 1)),
            std::string(rest.substr(second + 1))};
          finding.subject.clear();
          finding.notes.push_back("package: " + package.publisher + "/" + package.name);
          finding.notes.push_back("registry: " + package.registry);
          const auto &available = metadata.catalog->registry_candidates(package);
          if (cause.code == ResolverErrorCode::no_candidate)
            finding.message = "package not found";
          else if (cause.constraints.size() == 1)
          {
            const auto &requirement = cause.constraints.front().requirement;
            if (requirement.starts_with("exact "))
            {
              const auto requested = requirement.substr(6);
              finding.notes.push_back("requested: " + requested);
              const auto release = std::find_if(available.begin(), available.end(),
                [&](const RegistryCandidate &entry) { return version_text(entry.version) == requested; });
              if (release != available.end() && release->state == "revoked")
              {
                finding.message = "package version has been revoked";
                if (!release->reason.empty()) finding.notes.push_back("reason: " + release->reason);
              }
              else finding.message = "requested package version not found";
            }
            else
            {
              finding.message = "no package version satisfies the compatible requirement";
              finding.notes.push_back("requested: " + requirement);
            }
          }
          else
          {
            finding.message = "dependency version constraints conflict";
            for (std::size_t i = 0; i < std::min<std::size_t>(cause.constraints.size(), 6); ++i)
              finding.notes.push_back(cause.constraints[i].requirement +
                " via " + cause.constraints[i].dependencyPath);
          }
          if (finding.message != "package version has been revoked" && !available.empty())
          {
            std::string listed = "available: ";
            std::size_t count = 0;
            for (const auto &entry : available)
            {
              if (entry.state == "revoked") continue;
              if (count++ == 8) { listed += ", ..."; break; }
              if (count > 1) listed += ", ";
              listed += version_text(entry.version);
            }
            if (count) finding.notes.push_back(std::move(listed));
          }
        }
      }
      NativeDependencyMutationResult failure;
      failure.issues.push_back(std::move(finding));
      return failure;
    }
    const auto lock = make_resolved_lockfile(*graph.value);
    if (!lock.valid())
      return mutation_failure(NativeDependencyMutationCode::lock_failure,
        lock.issues.empty() ? "vix.lock" : lock.issues.front().identity,
        lock.issues.empty() ? "could not construct a valid lockfile" : lock.issues.front().message);
    std::optional<PackageContract> addedContract;
    std::string addedRevision;
    if (addedAlias)
    {
      const auto root = std::find_if(lock.value->roots.begin(), lock.value->roots.end(),
        [&](const LockRoot &entry) { return entry.alias == *addedAlias; });
      const auto requirement = std::find_if(candidate.packages.begin(), candidate.packages.end(),
        [&](const PackageRequirement &entry) { return entry.alias == *addedAlias; });
      const LockNode *selected = root == lock.value->roots.end() ? nullptr :
        node_for_id(*lock.value, root->node);
      if (selected && requirement != candidate.packages.end())
      {
        addedRevision = node_revision(*selected);
        if (const auto *registry = std::get_if<RegistryLockNode>(selected))
        {
          for (const auto &release : metadata.catalog->registry_candidates(registry->identity))
            if (release.version == registry->version) { addedContract = release.contract; break; }
        }
        else
        {
          const auto &git = std::get<GitLockNode>(*selected);
          const auto &declared = std::get<GitRequirement>(requirement->source);
          for (const auto &release : metadata.catalog->git_resolutions(
                 git.normalizedRepository, declared.revision))
            if (release.commit == git.commit) { addedContract = release.contract; break; }
        }
      }
      if (!addedContract)
        return mutation_failure(NativeDependencyMutationCode::metadata_failure, *addedAlias,
          "resolved package contract is unavailable for dependency presentation");
      if (candidate.targets.size() == 1 &&
          candidate.targets.front().kind == TargetKind::executable &&
          addedContract->exports.size() == 1 &&
          std::holds_alternative<NativeVixIntegration>(addedContract->integration))
      {
        candidate.targets.front().packageUses.push_back(
          {UsageVisibility::private_, *addedAlias, addedContract->exports.front().name});
        const auto associated = validate_native_project(candidate);
        if (!associated.valid())
          return mutation_failure(NativeDependencyMutationCode::invalid_project,
            associated.issues.front().subject, associated.issues.front().message);
      }
    }
    const auto serializedLock = serialize_lockfile(*lock.value);
    if (!serializedLock.valid())
      return mutation_failure(NativeDependencyMutationCode::lock_failure, "vix.lock",
        serializedLock.issues.empty() ? "could not serialize lockfile" : serializedLock.issues.front().message);
    std::optional<std::string> serializedManifest;
    if (writeManifest)
    {
      const auto serialized = serialize_native_manifest(candidate);
      if (!serialized.valid())
        return mutation_failure(NativeDependencyMutationCode::invalid_project, "vix.toml",
          serialized.issues.empty() ? "could not serialize project manifest" : serialized.issues.front().message);
      serializedManifest = *serialized.text;
    }
    try
    {
      if (serializedManifest && originalManifest)
        serializedManifest = manifest_comments::preserve(*originalManifest, std::move(*serializedManifest));
      if (snapshot_project_file(root_ / "vix.toml") != originalManifest ||
          snapshot_project_file(root_ / "vix.lock") != originalLock)
        return mutation_failure(
            NativeDependencyMutationCode::persistence_failure, "project state",
            "project state changed during dependency resolution; no state published");
    }
    catch (const std::exception &error)
    {
      return mutation_failure(NativeDependencyMutationCode::persistence_failure, "project state",
                              error.what());
    }
    NativeProjectStateTransaction transaction{root_, fileOperations_};
    const auto persisted = transaction.commit(writeManifest, serializedManifest, *serializedLock.text);
    if (!persisted.valid())
      return mutation_failure(NativeDependencyMutationCode::persistence_failure,
        persisted.issues.empty() ? "project state" : persisted.issues.front().path,
        persisted.issues.empty() ? "could not persist project state" : persisted.issues.front().message);
    NativeDependencyMutationResult result;
    result.succeeded = true;
    result.action = addedAlias ? NativeDependencyMutationAction::added : NativeDependencyMutationAction::updated;
    for (const auto &node : lock.value->nodes)
      if (const auto *registry = std::get_if<RegistryLockNode>(&node))
        for (const auto &release : metadata.catalog->registry_candidates(registry->identity))
          if (release.version == registry->version &&
              (release.state == "deprecated" || release.state == "yanked"))
            result.warnings.push_back(registry->identity.publisher + "/" + registry->identity.name +
              "@" + node_revision(node) + " is " + release.state + ": " + release.reason);
    if (addedAlias)
    {
      result.alias = *addedAlias;
      result.resolved = std::move(addedRevision);
      for (const auto &exported : addedContract->exports)
        result.exports.push_back(exported.name);
      if (candidate.targets.size() == 1 && !candidate.targets.front().packageUses.empty() &&
          candidate.targets.front().packageUses.back().requirementAlias == *addedAlias)
        result.associatedTarget = candidate.targets.front().name;
    }
    std::optional<Lockfile> beforeLock;
    if (originalLock)
    {
      const auto parsed = parse_lockfile_text(*originalLock);
      if (parsed.valid()) beforeLock = *parsed.value;
    }
    describe_lock_changes(result, beforeLock, *lock.value);
    return result;
  }

  NativeDependencyMutationResult NativeDependencyMutationService::prune_locked_and_commit(
    const NativeProject &original, NativeProject candidate, std::string_view removedAlias)
  {
    const auto validation = validate_native_project(candidate);
    if (!validation.valid())
      return mutation_failure(NativeDependencyMutationCode::invalid_project,
        validation.issues.front().subject, validation.issues.front().message);

    std::optional<std::string> manifestBytes, lockBytes;
    try
    {
      manifestBytes = snapshot_project_file(root_ / "vix.toml");
      lockBytes = snapshot_project_file(root_ / "vix.lock");
    }
    catch (const std::exception &error)
    {
      return mutation_failure(NativeDependencyMutationCode::persistence_failure, "project state", error.what());
    }
    if (!manifestBytes || !lockBytes)
      return mutation_failure(NativeDependencyMutationCode::lock_failure, "vix.lock",
        "a current lockfile is required to remove a dependency without changing the remaining versions");

    const auto persistedProject = parse_native_manifest_text(*manifestBytes);
    const auto parsedLock = parse_lockfile_text(*lockBytes);
    const auto originalText = serialize_native_manifest(original);
    const auto persistedText = persistedProject.valid()
      ? serialize_native_manifest(*persistedProject.value) : NativeManifestSerializationResult{};
    if (!originalText.valid() || !persistedText.valid() ||
        originalText.text != persistedText.text)
      return mutation_failure(NativeDependencyMutationCode::persistence_failure, "vix.toml",
        "project manifest changed during package removal; no state published");
    if (!parsedLock.valid())
      return mutation_failure(NativeDependencyMutationCode::lock_failure, "vix.lock",
        "locked dependency graph cannot be verified: " +
          (parsedLock.issues.empty() ? std::string{"invalid lockfile"} : parsedLock.issues.front().message));
    const auto status = evaluate_project_lock_state(original, parsedLock.value);
    if (status.state != ProjectLockState::current)
      return mutation_failure(NativeDependencyMutationCode::lock_failure, "vix.lock",
        "a valid current lockfile is required to preserve remaining dependencies: " +
          (status.issues.empty() ? std::string{"lockfile is missing or stale"} : status.issues.front().message));

    Lockfile pruned = *parsedLock.value;
    std::erase_if(pruned.roots, [&](const LockRoot &root) { return root.alias == removedAlias; });
    std::set<std::string> reachable;
    std::vector<std::string> pending;
    for (const auto &root : pruned.roots) pending.push_back(root.node);
    while (!pending.empty())
    {
      const auto id = std::move(pending.back());
      pending.pop_back();
      if (!reachable.insert(id).second) continue;
      const auto *node = node_for_id(pruned, id);
      if (!node)
        return mutation_failure(NativeDependencyMutationCode::lock_failure, "vix.lock",
          "locked dependency graph contains an unknown node");
      std::visit([&](const auto &value)
        { for (const auto &dependency : value.dependencies) pending.push_back(dependency.node); }, *node);
    }
    std::erase_if(pruned.nodes, [&](const LockNode &node)
      { return !reachable.contains(std::visit([](const auto &value) { return value.id; }, node)); });
    pruned.rootRequirementsDigest = project_requirements_digest(candidate);
    if (evaluate_project_lock_state(candidate, pruned).state != ProjectLockState::current)
      return mutation_failure(NativeDependencyMutationCode::lock_failure, "vix.lock",
        "pruned locked dependency graph failed validation");
    auto manifestText = serialize_native_manifest(candidate);
    const auto lockText = serialize_lockfile(pruned);
    if (!manifestText.valid() || !lockText.valid())
      return mutation_failure(NativeDependencyMutationCode::lock_failure, "project state",
        "could not serialize the verified dependency removal");
    try
    {
      manifestText.text = manifest_comments::preserve(*manifestBytes, std::move(*manifestText.text));
      if (snapshot_project_file(root_ / "vix.toml") != manifestBytes ||
          snapshot_project_file(root_ / "vix.lock") != lockBytes)
        return mutation_failure(NativeDependencyMutationCode::persistence_failure, "project state",
          "project state changed during package removal; no state published");
    }
    catch (const std::exception &error)
    {
      return mutation_failure(NativeDependencyMutationCode::persistence_failure, "project state", error.what());
    }
    NativeProjectStateTransaction transaction{root_, fileOperations_};
    const auto persisted = transaction.commit(true, *manifestText.text, *lockText.text);
    if (!persisted.valid())
      return mutation_failure(NativeDependencyMutationCode::persistence_failure, "project state",
        persisted.issues.empty() ? "could not publish dependency removal" : persisted.issues.front().message);
    NativeDependencyMutationResult result;
    result.succeeded = true;
    describe_lock_changes(result, parsedLock.value, pruned);
    return result;
  }

  NativeDependencyMutationResult NativeDependencyMutationService::commit_empty(
    const NativeProject &original, NativeProject candidate)
  {
    const auto validation = validate_native_project(candidate);
    if (!validation.valid())
      return mutation_failure(NativeDependencyMutationCode::invalid_project,
        validation.issues.front().subject, validation.issues.front().message);
    auto serialized = serialize_native_manifest(candidate);
    if (!serialized.valid())
      return mutation_failure(NativeDependencyMutationCode::invalid_project, "vix.toml",
        serialized.issues.empty() ? "could not serialize project manifest" : serialized.issues.front().message);
    std::optional<std::string> originalManifest, originalLock;
    try
    {
      originalManifest = snapshot_project_file(root_ / "vix.toml");
      originalLock = snapshot_project_file(root_ / "vix.lock");
      const auto persistedProject = originalManifest ? parse_native_manifest_text(*originalManifest) :
        ParseResult<NativeProject>{};
      const auto old = serialize_native_manifest(original);
      const auto current = persistedProject.valid()
        ? serialize_native_manifest(*persistedProject.value) : NativeManifestSerializationResult{};
      if (!old.valid() || !current.valid() || old.text != current.text)
        return mutation_failure(NativeDependencyMutationCode::persistence_failure, "project state",
          "project state changed during package removal; no state published");
      serialized.text = manifest_comments::preserve(*originalManifest, std::move(*serialized.text));
      if (snapshot_project_file(root_ / "vix.toml") != originalManifest ||
          snapshot_project_file(root_ / "vix.lock") != originalLock)
        return mutation_failure(NativeDependencyMutationCode::persistence_failure, "project state",
          "project state changed during package removal; no state published");
    }
    catch (const std::exception &error)
    {
      return mutation_failure(NativeDependencyMutationCode::persistence_failure,
        "project state", error.what());
    }
    NativeProjectStateTransaction transaction{root_, fileOperations_};
    const auto persisted = transaction.commit(true, *serialized.text, std::nullopt);
    if (!persisted.valid())
      return mutation_failure(NativeDependencyMutationCode::persistence_failure,
        persisted.issues.empty() ? "project state" : persisted.issues.front().path,
        persisted.issues.empty() ? "could not persist project state" : persisted.issues.front().message);
    NativeDependencyMutationResult result;
    result.succeeded = true;
    return result;
  }
}
