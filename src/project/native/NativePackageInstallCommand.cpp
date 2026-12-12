#include <vix/cli/project/native/NativePackageInstall.hpp>
#include <vix/env/Legacy.hpp>
#include <vix/cli/util/ProjectMutation.hpp>
#include <vix/cli/util/Ui.hpp>
#include <vix/cli/util/OperationProgress.hpp>

#include <vix/cli/project/native/GitPackageContentSource.hpp>
#include <vix/cli/project/native/PackageCommandRuntime.hpp>
#include <vix/cli/project/native/RegistryContentTransport.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/diagnostics/Catalog.hpp>
#include <vix/cli/diagnostics/IssueAdapters.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <optional>
#include <set>
#include <string>
#include <utility>

namespace vix::cli::project::native
{
  namespace fs = std::filesystem;

  namespace
  {
    void present_issue(diagnostics::Diagnostic issue, diagnostics::Category category)
    {
      diagnostics::present_diagnostic(issue, category, std::cerr);
    }

    void present_simple(std::string identity, std::string message,
                        diagnostics::Category category)
    {
      diagnostics::Diagnostic issue;
      issue.identity = std::move(identity);
      issue.title = std::move(message);
      present_issue(std::move(issue), category);
    }

    class OfflineRegistryContentSource final : public RegistryPackageContentSource
    {
    public:
      RegistryPackageContentSourceResult acquire(
        const RegistryContentLocation &,
        const RegistryPackageContentRequest &) override
      {
        return {RegistryPackageContentSourceStatus::not_found, std::nullopt,
          "offline policy forbids Registry source access"};
      }
    };

    class OfflineGitContentSource final : public GitPackageContentSource
    {
    public:
      GitPackageContentSourceResult acquire(const GitPackageContentRequest &) override
      {
        return {PackageContentSourceStatus::unavailable, {},
          "offline policy forbids Git source access"};
      }
    };
  }

  fs::path package_content_store_path()
  {
    if (const char *xdg = vix::env::legacy::getenv("XDG_CACHE_HOME"); xdg && *xdg)
      return fs::path{xdg} / "vix" / "package-content";
    if (const char *home = vix::env::legacy::getenv("HOME"); home && *home)
      return fs::path{home} / ".cache" / "vix" / "package-content";
    return {};
  }

  fs::path package_materialization_root(const fs::path &projectRoot)
  {
    return projectRoot / ".vix" / "packages";
  }

  int run_native_install_command(const std::vector<std::string> &arguments, const fs::path &workingDirectory)
  {
    const auto parsedArguments = parse_native_install_arguments(arguments);
    if (!parsedArguments.valid)
    {
      present_simple("arguments.unrecognized", parsedArguments.diagnostic,
                     diagnostics::Category::arguments);
      return 2;
    }
    util::ProjectMutationLock operation(workingDirectory);
    if (!operation.acquired())
    {
      present_simple("package.unrecognized", operation.error(), diagnostics::Category::package);
      return 1;
    }
    const AcquisitionMode acquisitionMode = parsedArguments.offline
        ? AcquisitionMode::offline
        : AcquisitionMode::online;
    const auto manifest = workingDirectory / "vix.toml";
    if (!fs::is_regular_file(manifest))
    {
      present_simple("manifest.missing", "native project requires vix.toml",
                     diagnostics::Category::manifest);
      return 1;
    }
    const auto project = parse_native_manifest_file(manifest);
    if (!project.valid())
    {
      if (!project.issues.empty())
        present_issue(diagnostics::from_parse_issue(project.issues.front()),
                      diagnostics::Category::manifest);
      else present_simple("manifest.unrecognized", "invalid project",
                          diagnostics::Category::manifest);
      return 1;
    }
    const auto lockPath = workingDirectory / "vix.lock";
    std::optional<Lockfile> lock;
    if (fs::exists(lockPath))
    {
      const auto parsedLock = parse_lockfile_file(lockPath);
      if (!parsedLock.valid())
      {
        if (!parsedLock.issues.empty())
          present_issue(diagnostics::from_parse_issue(parsedLock.issues.front()),
                        diagnostics::Category::manifest);
        else present_simple("manifest.unrecognized", "vix.lock is invalid",
                            diagnostics::Category::manifest);
        return 1;
      }
      lock = *parsedLock.value;
    }
    const auto lockStatus = evaluate_project_lock_state(*project.value, lock);
    if (lockStatus.state == ProjectLockState::not_required)
    {
      if (!util::quiet_progress)
        std::cout << "nothing to install\n";
      return 0;
    }
    if (lockStatus.state != ProjectLockState::current)
    {
      const auto code = lockStatus.state == ProjectLockState::missing ? NativePackageInstallIssueCode::lock_missing :
        lockStatus.state == ProjectLockState::stale ? NativePackageInstallIssueCode::lock_stale :
        lockStatus.state == ProjectLockState::unnecessary ? NativePackageInstallIssueCode::lock_unnecessary :
        NativePackageInstallIssueCode::lock_invalid;
      const auto detail = lockStatus.issues.empty() ? std::string{} : ": " + lockStatus.issues.front().message;
      present_issue(diagnostics::from_package_issue({code, lockPath.string(),
        "install requires a valid current lock; lock state is " +
        std::to_string(static_cast<int>(lockStatus.state)) + detail}),
        diagnostics::Category::package);
      return 1;
    }

    RegistryDirectoryBuildResult registryBuild;
    std::optional<RegistryRuntimeConfiguration> onlineRegistryConfiguration;
    const bool needsRegistry =
        std::any_of(lock->nodes.begin(), lock->nodes.end(), [](const auto &node)
                    { return std::holds_alternative<RegistryLockNode>(node); });
    if (parsedArguments.offline || !needsRegistry)
    {
      // Offline and Git-only installation does not load registry routing or metadata state.
      registryBuild = build_registry_directory({});
    }
    else
    {
      const auto configuration = load_active_registry_runtime_configuration();
      if (!configuration.valid())
      {
        present_simple("registry.unrecognized",
                       "invalid Registry runtime configuration: " + configuration.diagnostic,
                       diagnostics::Category::registry);
        return 1;
      }
      onlineRegistryConfiguration = *configuration.configuration;
      auto definitions = onlineRegistryConfiguration->registries;
      for (auto &definition : definitions)
        for (const auto &location : definition.locations)
          definition.contentLocations.push_back({location.descriptor});
      registryBuild = build_registry_directory(std::move(definitions));
    }
    if (!registryBuild.valid())
    {
      if (!registryBuild.issues.empty())
        present_issue(diagnostics::from_registry_issue(registryBuild.issues.front()),
                      diagnostics::Category::registry);
      else present_simple("registry.unrecognized", "invalid Registry content directory",
                          diagnostics::Category::registry);
      return 1;
    }

    const auto storePath = package_content_store_path();
    if (storePath.empty())
    {
      present_simple("package.unrecognized",
                     "cannot determine package content store path; set HOME or XDG_CACHE_HOME",
                     diagnostics::Category::package);
      return 1;
    }
    try
    {
      util::OperationProgress progress{"Installing packages"};
      if (onlineRegistryConfiguration)
      {
        std::string diagnostic;
        auto runtime = OnlinePackageMetadataRuntime::create(*onlineRegistryConfiguration,
          metadata_state_path(), fs::temp_directory_path() / "vix-git-metadata-install", diagnostic);
        if (!runtime)
        {
          progress.finish();
          present_simple("registry.unrecognized", "Registry metadata verification is unavailable: " +
            diagnostic, diagnostics::Category::registry);
          return 1;
        }
        std::set<std::string> visited;
        for (const auto &node : lock->nodes)
        {
          const auto *registry = std::get_if<RegistryLockNode>(&node);
          if (!registry) continue;
          const auto &identity = registry->identity;
          const auto key = identity.registry + "/" + identity.publisher + "/" + identity.name;
          if (!visited.insert(key).second) continue;
          const auto observed = runtime->source().registry_releases(identity);
          if (!observed.succeeded)
          {
            progress.finish();
            present_simple("registry.unrecognized", "could not verify current package lifecycle: " +
              observed.diagnostic, diagnostics::Category::registry);
            return 1;
          }
          for (const auto &lockedNode : lock->nodes)
          {
            const auto *locked = std::get_if<RegistryLockNode>(&lockedNode);
            if (!locked || locked->identity != identity) continue;
            const auto release = std::find_if(observed.releases.begin(), observed.releases.end(),
              [&](const RegistryCandidate &candidate) { return candidate.version == locked->version; });
            if (release == observed.releases.end() || release->contentDigest != locked->contentDigest)
            {
              progress.finish();
              present_simple("package.unrecognized", "locked package version does not match authenticated Registry metadata",
                diagnostics::Category::package);
              return 1;
            }
            if (release->state == "revoked")
            {
              progress.finish();
              diagnostics::Diagnostic finding;
              finding.identity = "package.unrecognized";
              finding.title = "package version has been revoked";
              finding.notes.push_back("package: " + identity.publisher + "/" + identity.name + "@" +
                std::to_string(locked->version.major) + "." +
                std::to_string(locked->version.minor) + "." +
                std::to_string(locked->version.patch));
              finding.notes.push_back("registry: " + identity.registry);
              if (!release->reason.empty()) finding.notes.push_back("reason: " + release->reason);
              present_issue(std::move(finding), diagnostics::Category::package);
              return 1;
            }
          }
        }
      }
      FilesystemPackageContentStore store{storePath};
      NativePackageInstallResult result;
      if (parsedArguments.offline)
      {
        OfflineRegistryContentSource registrySource;
        OfflineGitContentSource gitSource;
        result = install_native_project_packages(workingDirectory, acquisitionMode,
          *registryBuild.value, registrySource, gitSource, store,
          package_materialization_root(workingDirectory));
      }
      else
      {
        RequestsRegistryHttpsRequestExecutor httpsExecutor{
          [&](std::size_t count) { progress.transferred(count); }};
        SchemeRegistryContentTransport transport{httpsExecutor};
        TransportRegistryPackageContentSource registrySource{transport};
        NativeGitCommandRunner gitRunner;
        GitCliPackageContentSource gitSource{fs::temp_directory_path() / "vix-git-content-install", gitRunner};
        result = install_native_project_packages(workingDirectory, acquisitionMode,
          *registryBuild.value, registrySource, gitSource, store,
          package_materialization_root(workingDirectory));
      }
      progress.finish();
      if (!result.valid())
      {
        const auto &issue = result.issues.front();
        present_issue(diagnostics::from_package_issue(issue),
                      diagnostics::Category::package);
        return 1;
      }
      if (!util::quiet_progress)
      {
        const auto acquired =
            std::count_if(result.content.begin(), result.content.end(), [](const auto &entry)
                          { return entry.state == PackageContentAcquisitionState::acquired; });
        const auto reused = std::count_if(
            result.materializations.begin(), result.materializations.end(),
            [](const auto &entry) { return entry.state == PackageMaterializationState::reused; });
        const auto count = result.materializations.size();
        const auto noun = count == 1 ? " package" : " packages";
        if (acquired == 0 && static_cast<std::size_t>(reused) == result.materializations.size())
          style::message(std::cout, style::MessageKind::success,
            "Up to date " + std::to_string(count) + noun +
            (acquisitionMode == AcquisitionMode::offline ? " (offline)" : ""));
        else
          style::message(std::cout, style::MessageKind::success,
            "Installed " + std::to_string(count) + noun + " (" +
            std::to_string(acquired) + " acquired, " +
            std::to_string(result.content.size() - static_cast<std::size_t>(acquired)) +
            " reused)" +
            (acquisitionMode == AcquisitionMode::offline ? " (offline)" : ""));
      }
      return 0;
    }
    catch (const std::exception &error)
    {
      present_simple("package.unrecognized",
                     "install runtime failure: " + std::string(error.what()),
                     diagnostics::Category::package);
      return 1;
    }
  }
} // namespace vix::cli::project::native
