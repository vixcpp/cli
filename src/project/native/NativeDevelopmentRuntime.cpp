#include <vix/cli/project/native/NativeDevelopmentRuntime.hpp>
#include "PackageVerificationMetrics.hpp"
#include "NativePackageBuildStorage.hpp"
#include <vix/env/Legacy.hpp>
#include <vix/env/GetOr.hpp>
#include <vix/env/Has.hpp>
#include <vix/cli/util/Fs.hpp>
#include <vix/cli/project/native/NativeBuildState.hpp>
#include <vix/cli/project/native/NativeBuildPlanner.hpp>
#include <vix/cli/build/CompilationPolicy.hpp>
#include <vix/engine/NativeLinkOptions.hpp>
#include <vix/engine/NativeTestInvocation.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include <vix/engine/NativeHostEnvironment.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/CompileCommands.hpp>
#include <vix/cli/project/native/CanonicalHash.hpp>

#include <vix/cli/project/ProjectDiscovery.hpp>
#include <vix/cli/project/TargetSelection.hpp>
#include <vix/cli/project/TestSelection.hpp>
#include <vix/cli/project/cmake/CMakeFileApi.hpp>
#include <vix/cli/project/cmake/CMakeProjectAdapter.hpp>
#include <vix/cli/project/cmake/CTestExecution.hpp>
#include <vix/cli/project/native/GitPackageContentSource.hpp>
#include <vix/cli/project/native/Lockfile.hpp>
#include <vix/cli/project/native/NativePackageInstall.hpp>
#include <vix/cli/project/native/PackageMaterialization.hpp>
#include <vix/cli/project/native/PackageBuildGraph.hpp>
#include <vix/cli/project/native/PackageCommandRuntime.hpp>
#include <vix/cli/project/native/RegistryContentTransport.hpp>
#include <vix/cli/project/native/RegistryDirectory.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/CompileCommands.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeDependencyBuild.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/InterruptionScope.hpp>
#include <vix/engine/Preset.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

#if defined(__linux__)
#include <features.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace vix::cli::project::native
{
  namespace fs = std::filesystem;
  namespace
  {
    using vix::engine::native::NativeBuildLock;

    struct PreparedNativeBuild
    {
      NativeProject project;
      std::string configurationEvidence;
      Lockfile lock;
      std::vector<MaterializedLockedPackage> packages;
      fs::path projectRoot;
      fs::path sourceRoot;
      fs::path buildRoot;
      vix::engine::SanitizerMode diagnosticMode{vix::engine::SanitizerMode::None};
      bool snapshotFromCache{false};
      std::optional<project::ProjectSnapshot> snapshot;
    };

    struct NativeLocalSourceInputs
    {
      NativeProject project;
      std::vector<vix::engine::native::NativeConfigurationInput> configurationInputs;
      std::optional<vix::engine::native::NativeWorkspace> workspace;
    };

    struct VerifiedNativeInputs
    {
      NativeProject project;
      Lockfile lock;
      std::vector<MaterializedLockedPackage> packages;
      PackageBuildGraphResult graph;
      std::vector<vix::engine::native::NativeConfigurationInput> configurationInputs;
      std::optional<vix::engine::native::NativeWorkspace> workspace{};
    };

    std::vector<std::string> runnable_names(const VerifiedNativeInputs &inputs)
    {
      std::vector<std::string> names;
      if (inputs.workspace)
      {
        for (const auto &member : inputs.workspace->projects)
          for (const auto &candidate : member.project.targets)
            if (candidate.kind == TargetKind::executable)
              names.push_back(vix::engine::native::workspace_qualified_name(member.member, candidate.name));
      }
      else for (const auto &candidate : inputs.project.targets)
        if (candidate.kind == TargetKind::executable) names.push_back(candidate.name);
      return names;
    }

    std::string package_graph_issue_message(const PackageBuildGraphIssue &issue)
    {
      return issue.subject.empty() ? issue.message : issue.message + "; field: " + issue.subject;
    }

    NativeDevelopmentResult failure(std::string message, int exitCode = 1,
                                    NativeDevelopmentErrorCode error = NativeDevelopmentErrorCode::project_error,
                                    std::optional<project::ProjectError> projectError = std::nullopt,
                                    std::string output = {})
    {
      NativeDevelopmentResult result{};
      result.exitCode = exitCode;
      result.diagnostic = std::move(message);
      result.output = std::move(output);
      result.code = error;
      result.projectError = projectError;
      return result;
    }

    std::optional<NativeDevelopmentResult> native_link_environment_error()
    {
#if defined(__linux__)
      if (const auto issue = vix::engine::validate_gnu_native_link_options(
          vix::engine::split_compile_command(vix::env::get_or("LDFLAGS"))))
        return failure("LDFLAGS: " + issue->message, 2);
#endif
      return std::nullopt;
    }

    NativeDevelopmentResult success(std::string output = {})
    {
      NativeDevelopmentResult result{};
      result.exitCode = 0;
      result.diagnostic.clear();
      result.output = std::move(output);
      result.code = NativeDevelopmentErrorCode::none;
      result.projectError.reset();
      return result;
    }

    NativeDevelopmentErrorCode target_error_code(const std::optional<project::ProjectError> &error)
    {
      if (!error) return NativeDevelopmentErrorCode::project_error;
      switch (*error)
      {
      case project::ProjectError::target_not_found: return NativeDevelopmentErrorCode::target_not_found;
      case project::ProjectError::ambiguous_target: return NativeDevelopmentErrorCode::target_ambiguous;
      case project::ProjectError::target_not_buildable: return NativeDevelopmentErrorCode::target_not_buildable;
      case project::ProjectError::target_not_runnable: return NativeDevelopmentErrorCode::target_not_runnable;
      default: return NativeDevelopmentErrorCode::project_error;
      }
    }

    bool write_text(const fs::path &path, const std::string &text)
    {
      std::error_code error;
      fs::create_directories(path.parent_path(), error);
      if (error)
        return false;
      std::ofstream output(path, std::ios::binary | std::ios::trunc);
      if (!output)
        return false;
      output.write(text.data(), static_cast<std::streamsize>(text.size()));
      output.flush();
      return output.good();
    }

    bool write_text_if_changed(const fs::path &path, const std::string &text, bool &changed)
    {
      std::ifstream existing(path, std::ios::binary);
      if (existing)
      {
        const std::string old{std::istreambuf_iterator<char>{existing}, std::istreambuf_iterator<char>{}};
        if (old == text)
        {
          changed = false;
          return true;
        }
      }
      changed = true;
      return write_text(path, text);
    }

    using vix::engine::native::native_platform_identity;
    using vix::engine::native::native_toolchain_identity;

    const char *target_kind_name(project::TargetKind kind)
    {
      switch (kind)
      {
      case project::TargetKind::executable: return "executable";
      case project::TargetKind::static_library: return "static_library";
      case project::TargetKind::shared_library: return "shared_library";
      case project::TargetKind::module_library: return "module_library";
      case project::TargetKind::interface_library: return "interface_library";
      case project::TargetKind::object_library: return "object_library";
      case project::TargetKind::utility: return "utility";
      case project::TargetKind::unknown: return "unknown";
      }
      return "unknown";
    }

    std::optional<project::TargetKind> parse_target_kind(std::string_view value)
    {
      if (value == "executable") return project::TargetKind::executable;
      if (value == "static_library") return project::TargetKind::static_library;
      if (value == "shared_library") return project::TargetKind::shared_library;
      if (value == "module_library") return project::TargetKind::module_library;
      if (value == "interface_library") return project::TargetKind::interface_library;
      if (value == "object_library") return project::TargetKind::object_library;
      if (value == "utility") return project::TargetKind::utility;
      if (value == "unknown") return project::TargetKind::unknown;
      return std::nullopt;
    }

    bool relative_path_is_safe(const fs::path &path)
    {
      if (path.empty() || path.is_absolute()) return false;
      for (const auto &part : path)
        if (part == "..") return false;
      return true;
    }

    bool snapshot_cache_is_under_backend(const fs::path &path, const fs::path &backend)
    {
      const auto relative = path.lexically_normal().lexically_relative(backend.lexically_normal());
      return relative_path_is_safe(relative);
    }

    std::optional<project::ProjectSnapshot> read_native_snapshot_cache(
        const NativeBuildStateContext &context, std::string_view generatedDigest)
    {
      std::error_code ec;
      if (!fs::is_regular_file(context.snapshotCachePath, ec) || ec) return std::nullopt;
      try
      {
        std::ifstream input(context.snapshotCachePath, std::ios::binary);
        const auto cached = nlohmann::json::parse(input, nullptr, false, true);
        if (!cached.is_object() || cached.is_discarded() ||
            cached.value("schema", std::string{}) != "native-target-snapshot-v1" ||
            cached.value("context_id", std::string{}) != context.id ||
            cached.value("generated_input_sha256", std::string{}) != generatedDigest ||
            !cached.contains("project_name") || !cached.at("project_name").is_string() ||
            !cached.contains("snapshot_configuration") || !cached.at("snapshot_configuration").is_string() ||
            !cached.contains("targets") || !cached.at("targets").is_array() ||
            !cached.contains("artifacts") || !cached.at("artifacts").is_array())
          return std::nullopt;

        project::ProjectSnapshot snapshot;
        snapshot.project.root = context.projectRoot;
        snapshot.project.name = cached.at("project_name").get<std::string>();
        snapshot.context.buildRoot = context.backendDir;
        snapshot.context.configuration = cached.at("snapshot_configuration").get<std::string>();
        std::set<std::string> targetIds;
        std::set<std::string> targetNames;
        for (const auto &entry : cached.at("targets"))
        {
          if (!entry.is_object() || !entry.contains("id") || !entry.at("id").is_string() ||
              !entry.contains("name") || !entry.at("name").is_string() ||
              !entry.contains("kind") || !entry.at("kind").is_string() ||
              !entry.contains("buildable") || !entry.at("buildable").is_boolean() ||
              !entry.contains("runnable") || !entry.at("runnable").is_boolean())
            return std::nullopt;
          const auto id = entry.at("id").get<std::string>();
          const auto name = entry.at("name").get<std::string>();
          const auto kind = parse_target_kind(entry.at("kind").get<std::string>());
          if (id.empty() || name.empty() || !kind ||
              !targetIds.insert(id).second || !targetNames.insert(name).second)
            return std::nullopt;
          snapshot.project.targets.push_back({project::TargetId{id}, name, *kind,
            {entry.at("buildable").get<bool>(), entry.at("runnable").get<bool>()}});
        }
        for (const auto &entry : cached.at("artifacts"))
        {
          if (!entry.is_object() || !entry.contains("target") || !entry.at("target").is_string() ||
              !entry.contains("path") || !entry.at("path").is_string())
            return std::nullopt;
          const auto target = entry.at("target").get<std::string>();
          const fs::path relative{entry.at("path").get<std::string>()};
          if (!targetIds.contains(target) || !relative_path_is_safe(relative)) return std::nullopt;
          snapshot.artifacts.push_back({project::TargetId{target}, context.backendDir / relative});
        }
        return snapshot;
      }
      catch (const nlohmann::json::exception &)
      {
        return std::nullopt;
      }
    }

    void write_native_snapshot_cache(const NativeBuildStateContext &context,
                                     std::string_view generatedDigest,
                                     const project::ProjectSnapshot &snapshot)
    {
      try
      {
        nlohmann::json cached{
          {"schema", "native-target-snapshot-v1"},
          {"context_id", context.id},
          {"generated_input_sha256", generatedDigest},
          {"project_name", snapshot.project.name},
          {"snapshot_configuration", snapshot.context.configuration},
          {"targets", nlohmann::json::array()},
          {"artifacts", nlohmann::json::array()}};
        for (const auto &target : snapshot.project.targets)
          cached["targets"].push_back({
            {"id", target.id.value}, {"name", target.name}, {"kind", target_kind_name(target.kind)},
            {"buildable", target.capabilities.buildable}, {"runnable", target.capabilities.runnable}});
        for (const auto &artifact : snapshot.artifacts)
        {
          const auto relative = artifact.path.lexically_normal().lexically_relative(context.backendDir.lexically_normal());
          if (!snapshot_cache_is_under_backend(artifact.path, context.backendDir)) return;
          cached["artifacts"].push_back({{"target", artifact.target.value}, {"path", relative.generic_string()}});
        }
        (void)write_text(context.snapshotCachePath, cached.dump(2) + "\n");
      }
      catch (const nlohmann::json::exception &) {}
    }

    vix::engine::process::Command execution_command(std::vector<std::string> argv,
                                                    const fs::path &cwd,
                                                    vix::engine::SanitizerMode diagnosticMode,
                                                    std::vector<std::pair<std::string, std::string>> environment = {})
    {
      vix::engine::process::Command command;
      command.argv = std::move(argv);
      command.workingDirectory = cwd;
      command.environment = std::move(environment);
      const auto has = [&](std::string_view name) {
        return std::any_of(command.environment.begin(), command.environment.end(),
            [&](const auto &entry) {
#ifdef _WIN32
              const auto folded = [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; };
              return entry.first.size() == name.size() && std::equal(entry.first.begin(), entry.first.end(), name.begin(),
                  [&](char left, char right) { return folded(left) == folded(right); });
#else
              return entry.first == name;
#endif
            }) || vix::env::has(name);
      };
      if (diagnosticMode == vix::engine::SanitizerMode::Thread && !has("TSAN_OPTIONS"))
        command.environment.emplace_back("TSAN_OPTIONS", "halt_on_error=1:second_deadlock_stack=1:history_size=7:color=never");
      else
      {
        if (diagnosticMode == vix::engine::SanitizerMode::Undefined ||
            diagnosticMode == vix::engine::SanitizerMode::AddressUndefined)
        {
          if (!has("UBSAN_OPTIONS"))
            command.environment.emplace_back("UBSAN_OPTIONS", "halt_on_error=1:print_stacktrace=1:color=never");
        }
        if (diagnosticMode == vix::engine::SanitizerMode::Address ||
            diagnosticMode == vix::engine::SanitizerMode::AddressUndefined)
        {
          if (!has("ASAN_OPTIONS"))
            command.environment.emplace_back("ASAN_OPTIONS", "abort_on_error=1:"
#ifndef __APPLE__
            "detect_leaks=1:"
#endif
            "symbolize=1:allocator_may_return_null=1:fast_unwind_on_malloc=0:strict_init_order=1:check_initialization_order=1:color=never");
        }
      }
      return command;
    }

    vix::engine::process::Result execute(std::vector<std::string> argv, const fs::path &cwd = {},
                                         const NativeDevelopmentHooks *hooks = nullptr,
                                         vix::engine::SanitizerMode diagnosticMode = vix::engine::SanitizerMode::None)
    {
      if (hooks && hooks->execute)
      {
        const auto result = hooks->execute(argv, cwd, diagnosticMode);
        return {result.success, result.exitCode, {}, result.output, result.diagnostic, !result.output.empty()};
      }
      if (hooks && hooks->forwardInterrupts)
      {
        namespace process = vix::engine::process;
        auto command = execution_command(std::move(argv), cwd, diagnosticMode);
        command.mergeStdErr = false;
        process::ObservationOptions options;
        options.ownProcessGroup = true;
        options.forwardInterrupts = true;
        options.stopRequested = hooks->stopRequested;
        options.retainedBytes = 1024 * 1024;
        const auto observed = process::observe(command, options);
        const bool complete = observed.captureComplete && observed.evidenceComplete;
        return {observed.started,
                !complete && observed.exitCode == 0 ? 1 : observed.exitCode,
                {},
                observed.stdoutEvidence + observed.stderrEvidence,
                complete ? observed.errorMessage
                         : "Native configuration observation was interrupted or incomplete",
                observed.stdoutBytes != 0 || observed.stderrBytes != 0};
      }
      if (hooks && hooks->stopRequested)
      {
        namespace process = vix::engine::process;
        auto command = execution_command(std::move(argv), cwd, diagnosticMode);
        command.mergeStdErr = false;
        process::ObservationOptions options;
#ifndef _WIN32
        options.ownProcessGroup = true;
#endif
        options.stopRequested = hooks->stopRequested;
        options.retainedBytes = 64 * 1024;
        options.sink.write =
            [](void *, process::OutputStream stream, std::string_view bytes) noexcept
        {
          auto *sink = stream == process::OutputStream::stdout_stream ? stdout : stderr;
          return std::fwrite(bytes.data(), 1, bytes.size(), sink) == bytes.size() &&
                 std::fflush(sink) == 0;
        };
        const auto observed = process::observe(command, options);
        const bool incomplete = !observed.captureComplete || observed.sinkClosed;
        return {observed.started,
                incomplete && observed.exitCode == 0 ? 1 : observed.exitCode,
                {},
                {},
                incomplete ? "Test output capture was interrupted or incomplete"
                           : observed.errorMessage,
                false};
      }
      return vix::engine::process::execute(execution_command(std::move(argv), cwd, diagnosticMode));
    }

    std::optional<Lockfile> read_lock(const fs::path &root, const NativeProject &project,
                                      std::string &diagnostic, NativeDevelopmentErrorCode &errorCode)
    {
      const auto path = root / "vix.lock";
      if (project.packages.empty())
      {
        if (fs::exists(path))
        {
          const auto parsed = parse_lockfile_file(path);
          if (!parsed.valid())
          {
            diagnostic = "vix.lock is invalid";
            errorCode = NativeDevelopmentErrorCode::invalid_lock;
            return std::nullopt;
          }
          const auto state = evaluate_project_lock_state(project, parsed.value);
          if (state.state != ProjectLockState::not_required)
          {
            diagnostic = "lock state is not valid for a project without package requirements";
            errorCode = NativeDevelopmentErrorCode::invalid_lock;
            return std::nullopt;
          }
        }
        Lockfile empty;
        empty.rootRequirementsDigest = project_requirements_digest(project);
        return empty;
      }
      if (!fs::is_regular_file(path))
      {
        diagnostic = "package requirements exist but vix.lock is missing";
        errorCode = NativeDevelopmentErrorCode::missing_lock;
        return std::nullopt;
      }
      const auto parsed = parse_lockfile_file(path);
      if (!parsed.valid())
      {
        diagnostic = parsed.issues.empty() ? "vix.lock is invalid" : parsed.issues.front().message;
        errorCode = NativeDevelopmentErrorCode::invalid_lock;
        return std::nullopt;
      }
      const auto state = evaluate_project_lock_state(project, parsed.value);
      if (state.state != ProjectLockState::current)
      {
        diagnostic = "vix.lock is not current for vix.toml";
        errorCode = state.state == ProjectLockState::stale ? NativeDevelopmentErrorCode::stale_lock : NativeDevelopmentErrorCode::invalid_lock;
        return std::nullopt;
      }
      return *parsed.value;
    }

    std::optional<std::vector<MaterializedLockedPackage>> prepare_locked_packages(
        const fs::path &root, const NativeProject &project, const Lockfile &lock,
        AcquisitionMode mode, const NativeDevelopmentHooks *hooks,
        std::string &diagnostic, NativeDevelopmentErrorCode &errorCode)
    {
      std::vector<MaterializedLockedPackage> materialized;
      if (!project.packages.empty())
      {
        if (hooks && hooks->preparePackages)
        {
          auto packages = hooks->preparePackages(root, project, lock, mode, diagnostic);
          if (!packages)
          {
            errorCode = NativeDevelopmentErrorCode::package_preparation_failure;
            return std::nullopt;
          }
          materialized = std::move(*packages);
        }
        else
        {
        try
        {
          const auto storePath = package_content_store_path();
          if (storePath.empty())
          {
            diagnostic = "cannot determine package content store path; configure XDG_CACHE_HOME, HOME or a native Windows user profile";
            errorCode = NativeDevelopmentErrorCode::package_preparation_failure;
            return std::nullopt;
          }
          FilesystemPackageContentStore store{storePath};
          FilesystemPackageContentStore::VerificationSession verification{store};
          const auto plan = [&]()
          {
            VIX_P10P_TIMER(planNs);
            return required_package_content(lock);
          }();
          if (!plan.valid())
          {
            diagnostic = "could not derive required content from valid lock";
            errorCode = NativeDevelopmentErrorCode::package_preparation_failure;
            return std::nullopt;
          }
          bool registrySourceRequired = false;
          for (const auto &required : plan.required)
          {
            const auto inspected = verification.inspect(required.id);
            if (!inspected.valid() || !inspected.value || *inspected.value == PackageContentAvailability::corrupt)
            {
              diagnostic = "locked P10P content is corrupt or cannot be inspected: " + required.id.digest();
              return std::nullopt;
            }
            if (*inspected.value == PackageContentAvailability::missing && mode == AcquisitionMode::online)
              for (const auto &nodeId : required.nodeIds)
              {
                const auto node = std::find_if(lock.nodes.begin(), lock.nodes.end(), [&](const auto &entry)
                                               { return std::visit([&](const auto &value)
                                                                   { return value.id == nodeId; }, entry); });
                if (node != lock.nodes.end() && std::holds_alternative<RegistryLockNode>(*node))
                  registrySourceRequired = true;
              }
          }

          std::vector<RegistryDefinition> definitions;
          if (registrySourceRequired)
          {
            const auto runtime = load_active_registry_runtime_configuration();
            if (!runtime.valid())
            {
              diagnostic = runtime.diagnostic;
              return std::nullopt;
            }
            definitions = runtime.configuration->registries;
            for (auto &definition : definitions)
              for (const auto &location : definition.locations)
                definition.contentLocations.push_back({location.descriptor});
          }
          const auto directory = build_registry_directory(std::move(definitions));
          if (!directory.valid())
          {
            diagnostic = "Registry package-content routing configuration is invalid";
            return std::nullopt;
          }
          RequestsRegistryHttpsRequestExecutor executor{
            hooks ? hooks->transferBytes : std::function<void(std::size_t)>{}};
          SchemeRegistryContentTransport transport{executor};
          TransportRegistryPackageContentSource registrySource{transport};
          NativeGitCommandRunner runner;
          const auto gitWorkRoot = fs::temp_directory_path() /
                                   ("vix-git-content-build-" + std::to_string(
                                                                   std::chrono::steady_clock::now().time_since_epoch().count()));
          GitCliPackageContentSource gitSource{gitWorkRoot, runner};
          auto installed = install_native_project_packages(root, mode, *directory.value,
                                                           registrySource, gitSource, store, package_materialization_root(root),
                                                           &verification, &project, &lock);
          if (!installed.valid())
          {
            diagnostic = installed.issues.empty() ? "locked package preparation failed" : installed.issues.front().message;
            if (!installed.issues.empty() &&
                diagnostic.starts_with("package version has been revoked") &&
                !installed.issues.front().subject.empty())
            {
              const auto firstLine = diagnostic.find('\n');
              diagnostic = diagnostic.substr(0, firstLine) + "\npackage: " +
                installed.issues.front().subject +
                (firstLine == std::string::npos ? "" : diagnostic.substr(firstLine));
            }
            errorCode = NativeDevelopmentErrorCode::package_preparation_failure;
            return std::nullopt;
          }

          if (!plan.valid() || plan.required.size() != installed.materializations.size())
          {
            diagnostic = "installed content does not match the deterministic lock plan";
            errorCode = NativeDevelopmentErrorCode::package_preparation_failure;
            return std::nullopt;
          }
          const auto sharedStorage = detail::native_package_build_storage(lock);
          if (!sharedStorage.valid())
          {
            diagnostic = sharedStorage.diagnostic;
            errorCode = NativeDevelopmentErrorCode::package_preparation_failure;
            return std::nullopt;
          }
          for (std::size_t index = 0; index < plan.required.size(); ++index)
          {
            const auto &required = plan.required[index];
            const auto &materialization = installed.materializations[index];
            if (!materialization.path)
            {
              diagnostic = "package materialization did not return its root";
              errorCode = NativeDevelopmentErrorCode::package_preparation_failure;
              return std::nullopt;
            }
            const auto shared = materialize_package_content(required.id, verification, sharedStorage.sourceMaterializations);
            if (!shared.valid())
            {
              diagnostic = shared.issues.empty() ? "cannot materialize verified shared package sources" : shared.issues.front().message;
              errorCode = NativeDevelopmentErrorCode::package_preparation_failure;
              return std::nullopt;
            }
            for (const auto &node : required.nodeIds)
              materialized.push_back({node, required.id, *shared.path, sharedStorage.states.at(node)});
          }
        }
        catch (const std::exception &error)
        {
          diagnostic = error.what();
          errorCode = NativeDevelopmentErrorCode::package_preparation_failure;
          return std::nullopt;
        }
        }
      }

      return materialized;
    }

    std::optional<PreparedNativeBuild> prepare(const fs::path &inputRoot, AcquisitionMode mode,
                                               std::string_view presetName,
                                               vix::engine::SanitizerMode diagnosticMode,
                                               std::string &diagnostic,
                                               NativeDevelopmentErrorCode &errorCode,
                                               const NativeDevelopmentHooks *hooks,
                                               bool clean = false,
                                               const VerifiedNativeInputs *verified = nullptr)
    {
      const fs::path root = fs::absolute(inputRoot).lexically_normal();
      PreparedNativeBuild prepared;
      if (verified)
      {
        // The compatibility decision already verified this exact locked graph.
        // Reacquiring packages here could compile a different graph from the
        // one that selected CMake, or perform redundant materialization work.
        prepared.project = verified->project;
        prepared.lock = verified->lock;
        prepared.packages = verified->packages;
      }
      else
      {
        const auto manifest = parse_native_manifest_file(root / "vix.toml");
        if (!manifest.valid())
        {
          diagnostic = manifest.issues.empty() ? "vix.toml is invalid" : manifest.issues.front().message;
          if (std::any_of(manifest.issues.begin(), manifest.issues.end(), [](const ParseIssue &issue)
                          { return issue.fieldPath.starts_with("tests"); }))
            errorCode = NativeDevelopmentErrorCode::invalid_test_registration;
          return std::nullopt;
        }
        const auto projectValidation = validate_native_project(*manifest.value);
        if (!projectValidation.valid())
        {
          diagnostic = projectValidation.issues.front().message;
          if (std::any_of(projectValidation.issues.begin(), projectValidation.issues.end(), [](const ValidationIssue &issue)
                          { return issue.code == ValidationCode::invalid_test; }))
            errorCode = NativeDevelopmentErrorCode::invalid_test_registration;
          return std::nullopt;
        }
        auto lock = read_lock(root, *manifest.value, diagnostic, errorCode);
        if (!lock) return std::nullopt;
        prepared.project = *manifest.value;
        prepared.lock = *lock;
      }
      prepared.projectRoot = root;
      prepared.diagnosticMode = diagnosticMode;
      const auto preset = vix::engine::resolve_builtin_preset(std::string{presetName});
      if (!preset)
      {
        diagnostic = "unknown build preset";
        return std::nullopt;
      }
      auto contextToolchain = native_toolchain_identity(root);
      contextToolchain.buildEnvironmentIdentity =
          sha256_hex(native_compiler_environment_identity(contextToolchain.compilerPath, {}, nullptr, contextToolchain.compilerTarget));
      const auto context = make_native_build_state_context(
          root, preset->buildType == "Release" ? "release" : "development",
          native_platform_identity(), contextToolchain,
          preset->generator, diagnosticMode);
      prepared.configurationEvidence = native_build_context_metadata(context, {});
      prepared.sourceRoot = context.generatedSourceDir;
      prepared.buildRoot = context.backendDir;
      if (clean)
      {
        if (!reset_native_build_state_context(context, diagnostic))
        {
          errorCode = NativeDevelopmentErrorCode::build_failure;
          return std::nullopt;
        }
      }

      if (!verified)
      {
        auto acquired = prepare_locked_packages(root, prepared.project, prepared.lock,
            mode, hooks, diagnostic, errorCode);
        if (!acquired) return std::nullopt;
        prepared.packages = std::move(*acquired);
      }

      const auto graph = verified
          ? generate_package_build_graph(prepared.project, verified->graph, diagnosticMode)
          : generate_package_build_graph(prepared.project, root, prepared.lock,
                                        prepared.packages, diagnosticMode);
      if (!graph.valid())
      {
        diagnostic = graph.issues.empty() ? "native package build graph is invalid" : package_graph_issue_message(graph.issues.front());
        return std::nullopt;
      }
      const auto generatedCMake = prepared.sourceRoot / "CMakeLists.txt";
      const char *selectedSdkPrefix = vix::env::legacy::getenv("VIX_SELECTED_SDK_PREFIX");
      const std::string generatedDigest =
          sha256_hex(*graph.cmakeLists +
                     "\nVIX_SELECTED_SDK_PREFIX=" + (selectedSdkPrefix ? selectedSdkPrefix : ""));
      bool generatedInputChanged = false;
      if (!write_text_if_changed(generatedCMake, *graph.cmakeLists, generatedInputChanged))
      {
        diagnostic = "unable to publish generated native build graph";
        return std::nullopt;
      }
      const std::string expectedMetadata = native_build_context_metadata(context, generatedDigest);
      std::ifstream configuredSignatureInput(context.configuredInputSignaturePath, std::ios::binary);
      const std::string configuredInputSignature{
          std::istreambuf_iterator<char>{configuredSignatureInput}, std::istreambuf_iterator<char>{}};
      std::error_code cacheError;
      const bool hasCMakeCache = fs::is_regular_file(prepared.buildRoot / "CMakeCache.txt", cacheError) && !cacheError;
      cacheError.clear();
      bool hasGeneratorState = true;
      if (preset->generator.starts_with("Ninja"))
        hasGeneratorState = fs::is_regular_file(prepared.buildRoot / "build.ninja", cacheError) && !cacheError;
      else if (preset->generator == "Unix Makefiles")
        hasGeneratorState = fs::is_regular_file(prepared.buildRoot / "Makefile", cacheError) && !cacheError;
      std::ifstream contextMetadataInput(context.metadataPath, std::ios::binary);
      const std::string existingMetadata{
          std::istreambuf_iterator<char>{contextMetadataInput}, std::istreambuf_iterator<char>{}};
      cacheError.clear();
      const bool metadataExists = fs::is_regular_file(context.metadataPath, cacheError) && !cacheError;
      const bool metadataValid = metadataExists && existingMetadata == expectedMetadata;
      const bool backendConfigured = hasCMakeCache && hasGeneratorState;
      bool configuredSuccessfully = false;
      if (hooks && hooks->configure)
      {
        auto configured = hooks->configure(root, prepared.sourceRoot, prepared.buildRoot,
                                           prepared.project, prepared.lock, prepared.packages, presetName,
                                           diagnosticMode);
        if (!configured.success || !configured.snapshot)
        {
          diagnostic = configured.diagnostic.empty() ? "native project configuration failed" : configured.diagnostic;
          errorCode = NativeDevelopmentErrorCode::build_failure;
          return std::nullopt;
        }
        prepared.snapshot = std::move(*configured.snapshot);
        prepared.snapshot->project.root = root;
        prepared.snapshot->project.tests.clear();
        for (std::size_t index = 0; index < prepared.project.tests.size(); ++index)
        {
          const auto &registration = prepared.project.tests[index];
          if (!registration.command.empty())
          {
            prepared.snapshot->project.tests.push_back({project::TestId{"native-test:" + std::to_string(index)}, registration.name, std::nullopt});
            continue;
          }
          const auto target = project::select_target_by_name(*prepared.snapshot, registration.target);
          if (!target.success())
          {
            diagnostic = "registered test target is absent from the generated project snapshot";
            errorCode = NativeDevelopmentErrorCode::invalid_test_registration;
            return std::nullopt;
          }
          prepared.snapshot->project.tests.push_back({project::TestId{"native-test:" + std::to_string(index)}, registration.name,
                                                       target.target->id});
        }
        bool metadataChanged = false;
        if (!write_text_if_changed(context.metadataPath, expectedMetadata, metadataChanged))
        {
          diagnostic = "unable to write native build context metadata";
          errorCode = NativeDevelopmentErrorCode::build_failure;
          return std::nullopt;
        }
        if (!write_text(context.configuredInputSignaturePath, generatedDigest + "\n"))
        {
          diagnostic = "unable to write native configured-input signature";
          errorCode = NativeDevelopmentErrorCode::build_failure;
          return std::nullopt;
        }
        return prepared;
      }
      const bool configureRequired = !backendConfigured || !metadataValid || generatedInputChanged ||
        configuredInputSignature != generatedDigest + "\n";
      if (!configureRequired)
        prepared.snapshot = read_native_snapshot_cache(context, generatedDigest);
      const bool snapshotLoadedFromCache = prepared.snapshot.has_value();
      prepared.snapshotFromCache = snapshotLoadedFromCache;
      if (!prepared.snapshot)
      {
        if (configureRequired)
        {
          const auto query = project::cmake::prepare_cmake_file_api_query(prepared.buildRoot);
          if (!query.success())
          {
            diagnostic = "unable to prepare CMake target/artifact observation";
            return std::nullopt;
          }
          std::vector<std::string> configure{"cmake", "-S", prepared.sourceRoot.string(), "-B", prepared.buildRoot.string()};
          if (!preset->generator.empty())
          {
            configure.push_back("-G");
            configure.push_back(preset->generator);
          }
          if (!preset->buildType.empty())
            configure.push_back("-DCMAKE_BUILD_TYPE=" + preset->buildType);
          configure.push_back("-DCMAKE_EXPORT_COMPILE_COMMANDS=ON");
          const bool forwardInterrupts = hooks && hooks->forwardInterrupts;
          const auto configured = execute(std::move(configure),
            forwardInterrupts ? root : fs::path{}, forwardInterrupts ? hooks : nullptr);
          if (!configured.success())
          {
            diagnostic = configured.errorMessage.empty() ? configured.output : configured.errorMessage;
            errorCode = NativeDevelopmentErrorCode::build_failure;
            return std::nullopt;
          }
          configuredSuccessfully = true;
        }
        const project::ProjectLocation generated{prepared.sourceRoot, project::ProjectSystem::cmake};
        auto snapshot = project::cmake::load_cmake_target_snapshot(generated, {prepared.buildRoot, std::nullopt});
        if (!snapshot.success())
        {
          diagnostic = "unable to observe generated build targets";
          errorCode = NativeDevelopmentErrorCode::build_failure;
          return std::nullopt;
        }
        prepared.snapshot = std::move(*snapshot.snapshot);
      }
      prepared.snapshot->project.root = root;
      prepared.snapshot->project.tests.clear();
      for (std::size_t index = 0; index < prepared.project.tests.size(); ++index)
      {
        const auto &registration = prepared.project.tests[index];
        if (!registration.command.empty())
        {
          prepared.snapshot->project.tests.push_back({project::TestId{"native-test:" + std::to_string(index)}, registration.name, std::nullopt});
          continue;
        }
        const auto target = project::select_target_by_name(*prepared.snapshot, registration.target);
        if (!target.success())
        {
          diagnostic = "registered test target is absent from the generated project snapshot";
          errorCode = NativeDevelopmentErrorCode::invalid_test_registration;
          return std::nullopt;
        }
        prepared.snapshot->project.tests.push_back({project::TestId{"native-test:" + std::to_string(index)}, registration.name,
                                                    target.target->id});
      }
      if (configuredSuccessfully && !write_text(context.configuredInputSignaturePath, generatedDigest + "\n"))
      {
        diagnostic = "unable to write native configured-input signature";
        errorCode = NativeDevelopmentErrorCode::build_failure;
        return std::nullopt;
      }
      bool metadataChanged = false;
      if (!write_text_if_changed(context.metadataPath, expectedMetadata, metadataChanged))
      {
        diagnostic = "unable to write native build context metadata";
        errorCode = NativeDevelopmentErrorCode::build_failure;
        return std::nullopt;
      }
      if (!snapshotLoadedFromCache)
        write_native_snapshot_cache(context, generatedDigest, *prepared.snapshot);
      return prepared;
    }

    NativeDevelopmentResult build_prepared(PreparedNativeBuild &prepared,
                                           const std::optional<std::string> &requested, int jobs,
                                           const NativeDevelopmentHooks *hooks,
                                           bool silentSuccessfulBuild = false)
    {
      std::vector<std::string> command{"cmake", "--build", prepared.buildRoot.string()};
      if (requested)
      {
        const auto target = project::select_buildable_target_by_name(*prepared.snapshot, *requested);
        if (!target.success())
          return failure("target selection failed: " + std::string{project::to_string(*target.error)}, 2,
                         target_error_code(target.error), target.error);
        command.push_back("--target");
        command.push_back(target.target->name);
      }
      if (jobs > 0)
      {
        command.push_back("--parallel");
        command.push_back(std::to_string(jobs));
      }
      if (hooks && hooks->build)
      {
        auto result = hooks->build(prepared.sourceRoot, prepared.buildRoot, *prepared.snapshot, requested, jobs,
                                   prepared.diagnosticMode);
        if (!result.success || !result.snapshot)
          return failure(result.diagnostic.empty() ? "native build failed" : result.diagnostic,
                         result.exitCode == 0 ? 1 : result.exitCode, NativeDevelopmentErrorCode::build_failure);
        prepared.snapshot = std::move(*result.snapshot);
        return success(silentSuccessfulBuild ? std::string{} : std::move(result.output));
      }
      // CMake's progress belongs to stdout; compiler diagnostics belong to
      // stderr. Keep complete raw streams on disk while retaining only a
      // bounded prefix for semantic interpretation and the command result.
      std::ofstream stdoutLog(prepared.buildRoot / "vix-build-stdout.log",
                              std::ios::binary | std::ios::trunc);
      std::ofstream stderrLog(prepared.buildRoot / "vix-build-stderr.log",
                              std::ios::binary | std::ios::trunc);
      struct BuildLogSink
      {
        std::ofstream *out;
        std::ofstream *err;
      } logs{&stdoutLog, &stderrLog};
      vix::engine::process::Command processCommand;
      processCommand.argv = std::move(command);
      processCommand.mergeStdErr = false;
      vix::engine::process::ObservationOptions observationOptions;
      observationOptions.retainedBytes = 1024 * 1024;
      if (hooks && hooks->forwardInterrupts)
      {
        observationOptions.forwardInterrupts = true;
        observationOptions.ownProcessGroup = true;
      }
      if (hooks && hooks->stopRequested)
      {
        observationOptions.stopRequested = hooks->stopRequested;
#ifndef _WIN32
        observationOptions.ownProcessGroup = true;
#endif
      }
      if (stdoutLog && stderrLog)
      {
        observationOptions.sink.context = &logs;
        observationOptions.sink.write = [](void *context,
            vix::engine::process::OutputStream stream,
            std::string_view bytes) noexcept -> bool
        {
          auto &sink = *static_cast<BuildLogSink *>(context);
          auto &file = stream == vix::engine::process::OutputStream::stdout_stream ?
            *sink.out : *sink.err;
          file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
          return file.good();
        };
      }
      auto observed = vix::engine::process::observe(processCommand, observationOptions);
      stdoutLog.flush();
      stderrLog.flush();
      const bool complete = observed.captureComplete && observed.evidenceComplete &&
        !observed.sinkClosed && stdoutLog.good() && stderrLog.good();
      if (!observed.started || observed.exitCode != 0)
      {
        const std::string diagnostic = observed.errorMessage.empty() ?
          (observed.stderrEvidence.empty() ? observed.stdoutEvidence : observed.stderrEvidence) :
          observed.errorMessage;
        auto failed = failure(diagnostic, observed.exitCode == 0 ? 1 : observed.exitCode,
          NativeDevelopmentErrorCode::build_failure, std::nullopt,
          std::move(observed.stdoutEvidence));
        failed.stderrOutput = std::move(observed.stderrEvidence);
        failed.captureComplete = complete;
        return failed;
      }
      auto built = success(silentSuccessfulBuild ? std::string{} :
                           std::move(observed.stdoutEvidence));
      built.stderrOutput = std::move(observed.stderrEvidence);
      built.captureComplete = complete;
      return built;
    }

    bool native_engine_planner_enabled()
    {
      const auto value = vix::env::get_or("VIX_NATIVE_ENGINE_PLANNER");
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
      // Only the exact internal compatibility override selects legacy native
      // generation on a supported host. Toolchain admission remains in Engine.
      return value != "0";
#else
      return value == "1";
#endif
    }

    struct NativeBackendDecision
    {
      bool engine{false};
      std::string compatibilityReason;
      std::optional<NativeDevelopmentResult> error;
      std::optional<VerifiedNativeInputs> verified;
    };

    std::string manifest_issue_message(const ParseIssue &issue)
    {
      const auto safe = [](std::string_view text)
      {
        constexpr std::size_t maximum = 4096;
        auto encoded = nlohmann::json(std::string{text.substr(0, maximum)}).dump(
            -1, ' ', false, nlohmann::json::error_handler_t::replace);
        encoded = encoded.substr(1, encoded.size() - 2);
        if (text.size() > maximum) encoded += " [truncated]";
        return encoded;
      };
      std::string text = safe(issue.message);
      if (!issue.fieldPath.empty()) text += "; field: " + safe(issue.fieldPath);
      if (issue.location && !issue.location->source.empty())
      {
        text += "; source: " + safe(issue.location->source);
        if (issue.location->line) text += ":" + std::to_string(*issue.location->line);
        if (issue.location->column) text += ":" + std::to_string(*issue.location->column);
      }
      return text;
    }

    std::optional<NativeLocalSourceInputs> load_native_sources(const fs::path &root,
        const NativeDevelopmentHooks *hooks, NativeDevelopmentResult &error,
        const vix::engine::native::NativeSourcePlatform *platform = nullptr)
    {
      vix::engine::process::ObservationOptions observation;
      if (hooks) observation.stopRequested = hooks->stopRequested;
      auto document = vix::engine::native::read_native_project(root, &observation);
      if (document.cancelled)
      {
        error = failure("native project loading cancelled", 130, NativeDevelopmentErrorCode::process_execution_failure);
        error.cancelled = true;
        return std::nullopt;
      }
      if (!document.valid())
      {
        error = failure(document.issues.empty() ? "vix.toml is invalid" : manifest_issue_message(document.issues.front()), 2);
        return std::nullopt;
      }
      const auto manifestDigest = document.value->manifestIdentity;
      NativeProject parsed{std::move(document.value->project)};
      const bool workspaceDeclared = !parsed.members.empty() || std::any_of(parsed.targets.begin(), parsed.targets.end(),
          [](const auto &target) { return !target.localUses.empty(); });
      // Validate declarations before acquiring or materializing dependencies.
      // The graph resolver also validates its independent public inputs.
      const auto declarations = validate_native_project(parsed);
      if (!declarations.valid())
      {
        const auto &constraint = declarations.issues.front();
        error = failure(constraint.message + "; field: " + constraint.subject, 2);
        return std::nullopt;
      }
      if (vix::engine::native::has_native_feature_configuration(parsed))
      {
        if (!workspaceDeclared)
        {
          auto configured = vix::engine::native::configure_native_features(parsed);
          if (!configured.valid())
          {
            const auto &issue = configured.validation.issues.front();
            error = failure("native feature configuration: " + issue.subject + ": " + issue.message, 2);
            return std::nullopt;
          }
          parsed = NativeProject{std::move(*configured.project)};
        }
      }
      std::optional<vix::engine::native::NativeWorkspace> workspace;
      if (workspaceDeclared)
      {
        auto loaded = vix::engine::native::resolve_native_workspace(
            {".", root, parsed, manifestDigest, document.value->manifestBytes}, &observation, platform,
            ConditionalInputAvailability::deferred_to_native_plan);
        if (loaded.cancelled)
        {
          error = failure("native workspace loading cancelled", 130, NativeDevelopmentErrorCode::process_execution_failure);
          error.cancelled = true;
          return std::nullopt;
        }
        if (!loaded.valid())
        {
          error = failure(loaded.issues.empty() ? "native workspace is invalid" : manifest_issue_message(loaded.issues.front()), 2);
          return std::nullopt;
        }
        workspace = std::move(*loaded.value);
        if (vix::engine::native::has_native_feature_configuration(parsed))
          parsed = NativeProject{workspace->projects.front().project};
      }
      std::vector<vix::engine::native::NativeConfigurationInput> inputs;
      if (workspace) inputs = workspace->configurationInputs;
      else inputs.push_back({root / "vix.toml", manifestDigest});
      return NativeLocalSourceInputs{std::move(parsed), std::move(inputs), std::move(workspace)};
    }

    NativeBackendDecision select_native_backend(const fs::path &root,
        AcquisitionMode mode, const NativeDevelopmentHooks *hooks,
        std::optional<NativeLocalSourceInputs> sources = std::nullopt,
        const vix::engine::native::NativeSourcePlatform *platform = nullptr)
    {
      if (!native_engine_planner_enabled())
      {
        NativeBackendDecision unsupported;
        const auto manifest = parse_native_manifest_file(root / "vix.toml");
        if (manifest.valid() && manifest.value->format > 1)
          unsupported.error = failure("native manifest format 2 requires the native Engine backend", 2);
        return unsupported;
      }
      NativeBackendDecision decision;
      if (!sources)
      {
        NativeDevelopmentResult error;
        sources = load_native_sources(root, hooks, error, platform);
        if (!sources) { decision.error = std::move(error); return decision; }
      }
      auto &parsed = sources->project;
      auto workspace = std::move(sources->workspace);
      auto inputs = std::move(sources->configurationInputs);
      const auto lockDigest = vix::engine::sha256_file(root / "vix.lock");
      const auto previousLock = std::find_if(inputs.begin(), inputs.end(),
          [&](const auto &input) { return input.path == root / "vix.lock"; });
      if (previousLock != inputs.end())
      {
        if (previousLock->sha256 != lockDigest.value_or("") || previousLock->expectAbsent != !lockDigest.has_value())
        {
          decision.error = failure("native lockfile changed during preparation", 2);
          return decision;
        }
      }
      else inputs.push_back({root / "vix.lock", lockDigest.value_or(""), !lockDigest.has_value()});
      std::string diagnostic;
      NativeDevelopmentErrorCode code{NativeDevelopmentErrorCode::project_error};
      auto lock = read_lock(root, parsed, diagnostic, code);
      if (!lock)
      {
        decision.error = failure(std::move(diagnostic), 2, code);
        return decision;
      }
      auto packages = prepare_locked_packages(root, parsed, *lock,
          mode, hooks, diagnostic, code);
      if (!packages)
      {
        decision.error = failure(std::move(diagnostic), 2, code);
        return decision;
      }
      PackageBuildGraphResult graph;
      if (workspace) graph.resolvedTargets = workspace->targets;
      else graph = resolve_package_build_graph(parsed, root, *lock, *packages,
          RootImportAvailability::deferred_to_native_plan, platform, ConditionalInputAvailability::deferred_to_native_plan);
      if (!graph.valid())
      {
        decision.error = failure(graph.issues.empty() ? "verified native package graph is invalid" :
                                 package_graph_issue_message(graph.issues.front()), 2);
        return decision;
      }
      NativeBuildPlan configurationObservation;
      configurationObservation.configurationInputs = inputs;
      if (!vix::engine::native::native_plan_configuration_matches(configurationObservation, diagnostic))
      {
        decision.error = failure(std::move(diagnostic), 2);
        return decision;
      }
      decision.verified = VerifiedNativeInputs{std::move(parsed), std::move(*lock),
          std::move(*packages), std::move(graph), std::move(inputs), std::move(workspace)};
      for (const auto &package : decision.verified->graph.cmakePackages)
        for (const auto &exported : package.exportedTargets)
          for (const auto &target : decision.verified->graph.resolvedTargets)
            if (std::any_of(target.resolvedUses.begin(), target.resolvedUses.end(),
                [&](const auto &use) { return use.target == exported; }))
            {
              decision.compatibilityReason = "external CMake-config package " +
                  package.configName + " (locked node " + package.nodeId +
                  ", target " + exported + ")";
              if (decision.verified->project.format >= 2 ||
                  std::any_of(decision.verified->graph.resolvedTargets.begin(),
                    decision.verified->graph.resolvedTargets.end(),
                    [](const auto &entry) { return entry.projectFormat >= 2; }))
              {
                decision.error = failure("native manifest format 2 requires the native Engine backend; incompatible with " +
                    decision.compatibilityReason, 2);
                return decision;
              }
              if (!hooks || (!hooks->configure && !hooks->build))
                for (const char *tool : {"cmake", "ninja"})
                {
                  vix::engine::process::Command command;
                  command.argv = {tool, "--version"};
                  const auto observed = vix::engine::process::observe(command);
                  if (!observed.started || observed.exitCode != 0 || !observed.evidenceComplete)
                  {
                    decision.error = failure(std::string{tool} + " is required by " +
                        decision.compatibilityReason + " but is unavailable" +
                        (observed.errorMessage.empty() ? std::string{} :
                          ": " + observed.errorMessage), 2,
                        NativeDevelopmentErrorCode::build_failure);
                    return decision;
                  }
                }
              return decision;
            }
      decision.engine = true;
      return decision;
    }

    NativeDevelopmentResult build_native_with_engine(
        const fs::path &inputRoot, const std::optional<std::string> &target,
        int jobs, std::string_view presetName,
        vix::engine::SanitizerMode diagnosticMode, bool clean,
        const NativeBackendDecision &inputBackend, const NativeDevelopmentHooks *hooks,
        const std::set<std::string> &selectedRoots = {},
        const TestRegistration *compileTest = nullptr,
        const vix::engine::native::NativeBuildControls *controls = nullptr,
        std::string_view targetTriple = {}, const fs::path &sysroot = {})
    {
      const fs::path root = fs::absolute(inputRoot).lexically_normal();
      std::string diagnostic;
      std::optional<vix::engine::native::NativeToolchainEnvironment> selectedEnvironment;
#ifdef _WIN32
      vix::engine::process::ObservationOptions discovery;
      discovery.stopRequested = hooks ? hooks->stopRequested : nullptr; discovery.forwardInterrupts = true;
      auto resolvedEnvironment = vix::engine::native::resolve_native_host_environment(root, {}, {}, &discovery);
      if (!resolvedEnvironment.valid())
      {
        auto failed = failure(resolvedEnvironment.cancelled ? "native environment discovery cancelled" : resolvedEnvironment.issue,
            resolvedEnvironment.cancelled ? 130 : 2, NativeDevelopmentErrorCode::build_failure);
        failed.cancelled = resolvedEnvironment.cancelled; return failed;
      }
      selectedEnvironment = std::move(resolvedEnvironment.environment);
#endif
      const auto *environment = selectedEnvironment ? &*selectedEnvironment : nullptr;
      if (controls)
        if (const auto issue = vix::engine::native::native_build_controls_issue(*controls); !issue.empty())
          return failure(issue, 2, NativeDevelopmentErrorCode::build_failure);
      const auto preset = vix::engine::resolve_builtin_preset(std::string{presetName});
      if (!preset)
        return failure("unknown native build preset", 2);
      // The native plan does not model arbitrary environment compile flags.
      // Ignoring them would reuse an artifact built with a different ABI or
      // miss include-search changes. Require a manifest/toolchain declaration
      // until those inputs can be represented and validated in the plan.
      for (const char *name : {"CXXFLAGS", "CPPFLAGS"})
        if (!vix::engine::native::native_environment_value(environment, name).value_or("").empty())
          return failure(std::string{name} +
                         " is not supported by the native Engine planner because its effects "
                         "cannot be validated", 2,
                         NativeDevelopmentErrorCode::build_failure);
      std::optional<NativeBackendDecision> sharedBackend;
      std::optional<vix::engine::NativeDependencyPreparation> sharedPreparation;
      if (!compileTest && (!controls || vix::engine::native::native_emission_requires_final_artifact(*controls)))
      {
        std::map<std::string, fs::path> owners;
        for (const auto &package : inputBackend.verified->packages)
          if (!package.buildStateRoot.empty() && std::any_of(inputBackend.verified->graph.resolvedTargets.begin(),
              inputBackend.verified->graph.resolvedTargets.end(), [&](const auto &entry) { return entry.packageNodeId == package.nodeId; }))
            owners.emplace(package.nodeId, package.buildStateRoot);
        if (!owners.empty())
        {
          vix::engine::NativeBuildRequest request;
          request.projectRoot = root; request.target = target; request.jobs = jobs;
          request.environment = selectedEnvironment;
          request.profile = preset->buildType == "Release" ? "release" : "debug";
          request.diagnosticMode = diagnosticMode; request.sysroot = sysroot;
          if (controls) request.controls = *controls;
          request.forwardInterrupts = true; request.stopRequested = hooks ? hooks->stopRequested : nullptr;
          if (!targetTriple.empty()) request.targetTriple = std::string{targetTriple};
          request.resolvedTargets = inputBackend.verified->graph.resolvedTargets;
          const auto manifest = std::find_if(inputBackend.verified->configurationInputs.begin(),
              inputBackend.verified->configurationInputs.end(), [&](const auto &input) { return input.path == root / "vix.toml"; });
          if (manifest == inputBackend.verified->configurationInputs.end())
            return failure("verified native dependencies have no root manifest observation", 2);
          request.resolvedManifestIdentity = manifest->sha256;
          auto roots = selectedRoots;
          if (roots.empty()) for (const auto &candidate : inputBackend.verified->project.targets)
            if (candidate.defaultBuild && !candidate.hostTool && !vix::engine::native::native_target_is_imported(candidate) &&
                candidate.kind != TargetKind::interface_library) roots.insert(candidate.name);
          const auto platform = request.targetTriple ? vix::engine::native::native_source_platform_from_compiler_target(*request.targetTriple) :
              vix::engine::native::native_host_source_platform();
          const auto sdk = vix::engine::native::native_environment_value(nullptr, "VIX_SELECTED_SDK_PREFIX");
          request.usage = resolve_native_graph_sdk_usage(inputBackend.verified->graph,
              sdk && !sdk->empty() ? fs::path{std::u8string{sdk->begin(), sdk->end()}} : fs::path{}, diagnostic, target, roots, platform, controls);
          if (!diagnostic.empty()) return failure("native SDK usage metadata is unavailable: " + diagnostic, 2);
          if (request.usage) request.configurationInputs = native_sdk_configuration_inputs(*request.usage);
          // Do not acquire the consumer's build/signal ownership while Engine
          // builds independently locked shared dependency contexts.
          sharedPreparation = vix::engine::prepare_native_dependency_libraries(vix::engine::Engine{}, request, owners, roots);
          if (!sharedPreparation->success())
          {
            const bool cancelled = sharedPreparation->status == vix::engine::ExecutionStatus::Cancelled;
            auto failed = failure(sharedPreparation->diagnostic, cancelled ? 130 : 1,
                cancelled ? NativeDevelopmentErrorCode::process_execution_failure : NativeDevelopmentErrorCode::build_failure);
            failed.cancelled = cancelled;
            for (const auto &library : sharedPreparation->libraries)
              for (const auto *execution : {&library.result.preparation.execution, &library.result.execution})
                for (const auto &task : execution->taskResults)
                { failed.output += task.stdoutEvidence; failed.stderrOutput += task.stderrEvidence; }
            return failed;
          }
          sharedBackend = inputBackend;
          sharedBackend->verified->graph.resolvedTargets = sharedPreparation->targets;
        }
      }
      const auto &backend = sharedBackend ? *sharedBackend : inputBackend;
      vix::engine::InterruptionScope signals(true);
      if (!signals.valid()) return failure("process interruption ownership is unavailable", 2);
      vix::engine::process::ObservationOptions observation;
      observation.stopRequested = hooks ? hooks->stopRequested : nullptr;
      observation.stopContext = &signals;
      observation.pollStop = [](void *context) noexcept
      { return static_cast<vix::engine::InterruptionScope *>(context)->signal() != 0; };
      observation.ownProcessGroup = true;
      const auto stopped = [&] { return signals.signal() != 0 ||
          (observation.stopRequested && observation.stopRequested->load()); };
      const auto cancelled = []
      {
        auto result = failure("native Engine build cancelled", 130, NativeDevelopmentErrorCode::process_execution_failure);
        result.cancelled = true;
        return result;
      };
      if (stopped()) return cancelled();
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
      NativeBuildLock buildLock(root, observation.stopRequested, &signals);
      if (!buildLock.valid())
      {
        if (buildLock.cancelled())
        {
          auto waitingCancellation = failure("native Engine build cancelled while waiting for the build lock",
                                   130, NativeDevelopmentErrorCode::process_execution_failure);
          waitingCancellation.cancelled = true;
          return waitingCancellation;
        }
        return failure("cannot lock native Engine build-state root", 1,
                       NativeDevelopmentErrorCode::build_failure);
      }
#endif
      auto requestedTarget = target;
      std::set<std::string> defaultTargets;
      if (!selectedRoots.empty()) defaultTargets = selectedRoots;
      if (backend.verified->workspace)
      {
        if (selectedRoots.empty()) defaultTargets = backend.verified->workspace->defaultTargets;
        if (!selectedRoots.empty())
        {
          defaultTargets.clear();
          for (const auto &name : selectedRoots)
          {
            const auto found = backend.verified->workspace->targetIdentities.find(name);
            if (found == backend.verified->workspace->targetIdentities.end())
              return failure("workspace target was not found: " + name, 2);
            defaultTargets.insert(found->second);
          }
        }
        if (requestedTarget)
        {
          const auto found = backend.verified->workspace->targetIdentities.find(*requestedTarget);
          if (found == backend.verified->workspace->targetIdentities.end())
            return failure("workspace target was not found: " + *requestedTarget, 2);
          requestedTarget = found->second;
        }
      }
      std::optional<TestRegistration> mappedCompileTest;
      if (compileTest)
      {
        mappedCompileTest = *compileTest;
        mappedCompileTest->target = requestedTarget.value_or(compileTest->target);
      }
      const auto sourcePlatform = targetTriple.empty() ? vix::engine::native::native_host_source_platform() :
          vix::engine::native::native_source_platform_from_compiler_target(targetTriple);
      const bool foreignIntermediate = sourcePlatform.operatingSystem &&
          sourcePlatform.operatingSystem != vix::engine::native::NativeOperatingSystem::linux_;
      const vix::engine::native::NativeBuildControls defaultControls;
      if (const auto issue = vix::engine::native::gnu_native_target_capability_issue(sourcePlatform, controls ? *controls : defaultControls,
              diagnosticMode, compileTest != nullptr); !issue.empty())
        return failure(issue, 2, NativeDevelopmentErrorCode::build_failure);
      if (foreignIntermediate && sourcePlatform.operatingSystem != vix::engine::native::native_host_source_platform().operatingSystem && targetTriple.empty())
        return failure("non-Linux native emission requires an explicit -p/--platform assertion", 2, NativeDevelopmentErrorCode::build_failure);
      auto languages = vix::engine::native::native_source_languages(backend.verified->project,
          backend.verified->graph.resolvedTargets, requestedTarget, defaultTargets,
          controls && controls->emit && !vix::engine::native::native_emission_requires_final_artifact(*controls), &sourcePlatform);
      if (!languages.valid()) return failure(languages.issues.front(), 2);
      if (backend.verified->project.format == 1 && !std::any_of(backend.verified->graph.resolvedTargets.begin(),
          backend.verified->graph.resolvedTargets.end(), [](const auto &entry) { return entry.projectFormat >= 2; }))
      { languages.c = false; languages.cxx = true; } // Preserve format 1's C++ backend contract.
      const bool targetRuntimeLink = (sourcePlatform.operatingSystem == vix::engine::native::NativeOperatingSystem::android ||
          sourcePlatform.operatingSystem == vix::engine::native::NativeOperatingSystem::wasi ||
          sourcePlatform.operatingSystem == vix::engine::native::NativeOperatingSystem::macos ||
          sourcePlatform.operatingSystem == vix::engine::native::NativeOperatingSystem::windows) && languages.linkRequired;
      const bool runtimeFreeTarget = (sourcePlatform.operatingSystem == vix::engine::native::NativeOperatingSystem::wasi ||
          sourcePlatform.operatingSystem == vix::engine::native::NativeOperatingSystem::macos) &&
          vix::engine::native::native_disables_default_libraries(controls ? *controls : defaultControls,
              vix::engine::split_compile_command(vix::engine::native::native_environment_value(environment, "LDFLAGS").value_or("")));
      const auto probeMode = vix::engine::native::native_toolchain_probe_mode(sourcePlatform, languages.linkRequired, runtimeFreeTarget);
      const auto primaryLanguage = languages.cxx ? NativeLanguage::cxx : NativeLanguage::c;
      vix::engine::InputFingerprintSession compilerInputs;
      const auto toolchain = native_toolchain_identity(root, {}, &observation, primaryLanguage, environment, {}, &compilerInputs, probeMode, sysroot);
      if (stopped()) return cancelled();
      if (toolchain.compilerPath.starts_with("unresolved-sha256:"))
      {
        const auto configured = vix::engine::native::native_environment_value(environment, languages.cxx ? "CXX" : "CC").value_or("");
        return failure(std::string{languages.cxx ? "C++ compiler " : "C compiler "} +
                       (configured.empty() ? (languages.cxx ? "c++" : "cc") : configured) +
                       " was not found", 2, NativeDevelopmentErrorCode::build_failure);
      }
      if (!toolchain.compilerProgramsIssue.empty())
        return failure("cannot observe selected native compiler programs: " + toolchain.compilerProgramsIssue, 2,
            NativeDevelopmentErrorCode::build_failure);
      if (!sysroot.empty() && toolchain.compilerFamily == "unknown")
        return failure("cannot qualify the selected native sysroot, compiler or target headers", 2, NativeDevelopmentErrorCode::build_failure);
      if (targetRuntimeLink && !runtimeFreeTarget && toolchain.compilerFamily == "unknown")
        return failure(sourcePlatform.operatingSystem == vix::engine::native::NativeOperatingSystem::android ?
            "Android target SDK headers or compiler facts could not be observed; intermediate-only emission does not establish final-link support" :
            sourcePlatform.operatingSystem == vix::engine::native::NativeOperatingSystem::macos ?
            "macOS target SDK headers or compiler facts could not be observed; compiler-only emission does not establish final-link support" :
            "WASI target SDK headers or compiler facts could not be observed; compiler-only emission does not establish final-link support", 2,
            NativeDevelopmentErrorCode::build_failure);
      if (toolchain.compilerFamily != "gcc" && toolchain.compilerFamily != "clang" && toolchain.compilerFamily != "apple-clang" && toolchain.compilerFamily != "msvc")
        return failure("cannot qualify native compiler " + toolchain.compilerPath +
                       "; native Engine requires an identified supported compiler dialect", 2,
                       NativeDevelopmentErrorCode::build_failure);
      const auto hostIdentity = native_platform_identity();
      if (targetTriple.empty() ? !vix::engine::native::native_host_toolchain_compatible(toolchain) :
          (!vix::engine::native::native_compiler_targets_equivalent(targetTriple, toolchain.compilerTarget) || !vix::engine::native::native_toolchain_matches(toolchain, sourcePlatform)))
        return failure(targetTriple.empty() ? "native Engine planner requires a compiler targeting the supported host architecture" :
            "native -p/--platform must match the selected compiler target; configure CC and CXX for the declared triple", 2,
                       NativeDevelopmentErrorCode::build_failure);
      if (controls)
        if (const auto issue = vix::engine::native::native_toolchain_build_controls_issue(*controls, diagnosticMode, toolchain.compilerFamily); !issue.empty())
          return failure(issue, 2, NativeDevelopmentErrorCode::build_failure);
      std::optional<NativeToolchainIdentity> cTools;
      if (languages.c)
        cTools = primaryLanguage == NativeLanguage::c ? toolchain :
            native_toolchain_identity(root, {}, &observation, NativeLanguage::c, environment, {}, &compilerInputs, probeMode, sysroot);
      if (stopped()) return cancelled();
      if (cTools)
        if (const auto finding = vix::engine::native::native_toolchain_observation_diagnostic(*cTools, NativeLanguage::c))
          return failure(finding->title, 2, NativeDevelopmentErrorCode::build_failure);
      if (cTools && !targetTriple.empty() && !vix::engine::native::native_compiler_targets_equivalent(targetTriple, cTools->compilerTarget))
        return failure("native C compiler does not match -p/--platform", 2, NativeDevelopmentErrorCode::build_failure);
      const std::string compiler = toolchain.compilerPath;
      const auto identity = vix::engine::native::native_toolchain_identity_material(toolchain);
      const std::string profile = preset->buildType == "Release" ? "release" : "debug";
      auto contextToolchain = toolchain;
      contextToolchain.buildEnvironmentIdentity =
          sha256_hex(vix::engine::native::native_compiler_environment_identity(
              compiler, &observation, root, cTools ? &*cTools : nullptr, environment, &compilerInputs, nullptr, toolchain.compilerTarget, toolchain.sysroot, toolchain.compilerFamily));
      if (stopped()) return cancelled();
      const auto context = make_native_build_state_context(
          root, profile, vix::engine::native::native_host_toolchain_compatible(toolchain)
              ? hostIdentity : toolchain.compilerTarget, contextToolchain, "native-engine", diagnosticMode);
      if (clean && !reset_native_build_state_context(context, diagnostic))
        return failure(std::move(diagnostic), 1, NativeDevelopmentErrorCode::build_failure);
      vix::engine::NativePreparationResult preparation;
      const bool needsPreparation = vix::engine::native::has_native_generation(backend.verified->project) ||
          std::any_of(backend.verified->graph.resolvedTargets.begin(), backend.verified->graph.resolvedTargets.end(), [](const auto &entry) {
            return entry.generation || entry.target.hostTool || !entry.target.generatedSources.empty() ||
                !entry.target.generatedIncludes.empty() || !entry.target.generatorUses.empty();
          });
      if (needsPreparation)
      {
        vix::engine::NativePreparationRequest request;
        request.plan = vix::engine::native::plan_native_generation(backend.verified->project,
            backend.verified->graph.resolvedTargets, root, requestedTarget, defaultTargets,
            !compileTest && (!controls || vix::engine::native::native_emission_requires_final_artifact(*controls)), &sourcePlatform);
        request.projectRoot = root; request.stateRoot = context.backendDir / ".vix-generators";
        request.configurationIdentity = context.id;
        request.targetPlatform = sourcePlatform;
        request.configurationInputs = backend.verified->configurationInputs;
        vix::engine::Options options; options.jobs = jobs; options.stopRequested = observation.stopRequested;
        preparation = vix::engine::Engine{}.prepare_native_inputs(request, options, signals);
        if (!preparation.success())
        {
          std::string stdoutEvidence, stderrEvidence;
          for (const auto &task : preparation.execution.taskResults)
          { stdoutEvidence += task.stdoutEvidence; stderrEvidence += task.stderrEvidence; }
          auto failed = failure(preparation.diagnostic, preparation.execution.exitCode == 0 ? 1 : preparation.execution.exitCode,
              NativeDevelopmentErrorCode::build_failure, std::nullopt, std::move(stdoutEvidence));
          failed.stderrOutput = std::move(stderrEvidence);
          failed.cancelled = preparation.execution.status == vix::engine::ExecutionStatus::Cancelled;
          return failed;
        }
      }
      if (needsPreparation) compilerInputs = vix::engine::InputFingerprintSession{};
      if (compilerInputs.file_content_identity(toolchain.compilerPath) != toolchain.executableContentIdentity ||
          (cTools && compilerInputs.file_content_identity(cTools->compilerPath) != cTools->executableContentIdentity))
        return failure("selected native compiler changed after toolchain observation", 1, NativeDevelopmentErrorCode::build_failure);
      const auto sdk = vix::engine::native::native_environment_value(nullptr, "VIX_SELECTED_SDK_PREFIX");
      auto plan = plan_resolved_native_graph(backend.verified->project, backend.verified->graph,
          root, context.backendDir,
          compiler, identity, profile, diagnosticMode, requestedTarget,
          sdk && !sdk->empty() ? fs::path{std::u8string{sdk->begin(), sdk->end()}} : fs::path{}, toolchain.libstdcxxAbi, cTools ? &*cTools : nullptr, defaultTargets, &observation,
          mappedCompileTest ? &*mappedCompileTest : nullptr, needsPreparation ? &preparation.inputs : nullptr, controls, &compilerInputs, &toolchain, environment);
      if (compilerInputs.file_content_identity(toolchain.compilerPath) != toolchain.executableContentIdentity ||
          (cTools && compilerInputs.file_content_identity(cTools->compilerPath) != cTools->executableContentIdentity))
      {
        std::string ignored; vix::engine::ExecutionResult incomplete;
        (void)publish_native_plan_outputs(plan, incomplete, ignored);
        return failure("selected native compiler changed during planning", 1, NativeDevelopmentErrorCode::build_failure);
      }
      plan.configurationInputs.insert(plan.configurationInputs.end(),
          backend.verified->configurationInputs.begin(), backend.verified->configurationInputs.end());
      if (backend.verified->workspace)
        vix::engine::native::name_workspace_artifacts(plan, *backend.verified->workspace, target);
      if (stopped())
      {
        vix::engine::ExecutionResult interrupted;
        interrupted.status = vix::engine::ExecutionStatus::Cancelled;
        interrupted.exitCode = 130;
        std::string ignored;
        (void)publish_native_plan_outputs(plan, interrupted, ignored);
        return cancelled();
      }
      if (!plan.valid())
        return failure(plan.issues.empty() ? "native Engine planning failed" : plan.issues.front(),
                       2, NativeDevelopmentErrorCode::build_failure);
      if (hooks && hooks->buildConfiguration)
      {
        const auto selectedPolicy = vix::engine::resolve_native_compilation_policy(toolchain.compilerFamily, profile, diagnosticMode);
        if (!selectedPolicy) return failure("selected native compilation policy is unavailable", 2, NativeDevelopmentErrorCode::build_failure);
        const auto &policy = *selectedPolicy;
        const char *sanitizer =
            diagnosticMode == vix::engine::SanitizerMode::Address ? "Address"
            : diagnosticMode == vix::engine::SanitizerMode::Undefined ? "Undefined"
            : diagnosticMode == vix::engine::SanitizerMode::Thread ? "Thread"
            : diagnosticMode == vix::engine::SanitizerMode::AddressUndefined
                ? "Address + Undefined" : "none";
        std::string linker = "compiler default";
        if (const auto flags = vix::engine::native::native_environment_value(environment, "LDFLAGS"); flags && !flags->empty())
          for (const auto &option : vix::engine::split_compile_command(*flags))
            if (option.rfind("-fuse-ld=", 0) == 0)
              linker = option.substr(sizeof("-fuse-ld=") - 1) + " (LDFLAGS)";
        std::ostringstream configuration;
        configuration << "build configuration:\n"
                      << "  compiler: " << toolchain.compilerPath << " ("
                      << toolchain.compilerFamily << ' ' << toolchain.compilerVersion << ")\n"
                      << "  target: " << toolchain.compilerTarget << "\n"
                      << "  profile: " << (profile == "release" ? "Release" : "Debug") << "\n"
                      << "  optimization: " << policy.compileOptions.front()
                      << " (profile or sanitizer)\n"
                      << "  NDEBUG: " << (profile == "release" ? "enabled" : "disabled") << "\n"
                      << "  debug information: "
                      << (profile == "debug" || diagnosticMode != vix::engine::SanitizerMode::None
                              ? "enabled" : "not imposed") << "\n"
                      << "  sanitizer: " << sanitizer << "\n"
                      << "  linker: " << linker << "\n"
                      << "  cache: " << (plan.tasks.empty() ? "HIT" : "REBUILD") << "\n";
        for (const auto &candidate : backend.verified->project.targets)
          for (const auto &artifact : plan.artifacts)
            if (artifact.target == candidate.name)
            {
              const auto standard = plan.minimumCxxStandards.find(artifact.target);
              if (standard != plan.minimumCxxStandards.end())
                configuration << "  target standard: " << candidate.name << " C++"
                              << (standard->second == CxxStandard::cxx23 ? "23" : "20") << "\n";
              if (const auto c = plan.minimumCStandards.find(artifact.target); c != plan.minimumCStandards.end())
                configuration << "  target standard: " << candidate.name << " C"
                              << (c->second == CStandard::c99 ? "99" : c->second == CStandard::c11 ? "11" : "17") << "\n";
            }
        const auto description = configuration.str();
        hooks->buildConfiguration(description);
      }
      std::size_t sharedTasks = 0;
      if (sharedPreparation) for (const auto &library : sharedPreparation->libraries)
        sharedTasks += library.result.plan.tasks.size() + library.result.preparation.plan.tasks.size();
      if (hooks && hooks->planReady) hooks->planReady(plan.tasks.size() + preparation.plan.tasks.size() + sharedTasks);

      vix::engine::Options options;
      options.projectDir = root;
      options.buildDir = plan.buildRoot;
      options.preset = presetName;
      options.jobs = jobs;
      options.stopRequested = observation.stopRequested;
      options.forwardInterrupts = true;
      if (hooks && hooks->engineEvent)
      {
        if (hooks->showInternalTaskIdentities)
          options.onEvent = hooks->engineEvent;
        else
        {
          std::map<std::string, std::string> displayNames = plan.targetNames;
          for (const auto &entry : backend.verified->graph.resolvedTargets)
          {
            if (entry.packageNodeId.empty()) continue;
            const auto node = std::find_if(backend.verified->lock.nodes.begin(),
              backend.verified->lock.nodes.end(), [&](const LockNode &candidate)
              { return std::visit([&](const auto &value)
                  { return value.id == entry.packageNodeId; }, candidate); });
            if (node == backend.verified->lock.nodes.end()) continue;
            std::string package;
            if (const auto *registry = std::get_if<RegistryLockNode>(&*node))
              package = registry->identity.publisher + "/" + registry->identity.name + "@" +
                std::to_string(registry->version.major) + "." +
                std::to_string(registry->version.minor) + "." +
                std::to_string(registry->version.patch);
            else
            {
              const auto &git = std::get<GitLockNode>(*node);
              const auto slash = git.normalizedRepository.find_last_of("/:");
              package = git.normalizedRepository.substr(slash == std::string::npos ? 0 : slash + 1) +
                "@" + git.commit.substr(0, 8);
            }
            displayNames.emplace(entry.buildName, package + "/" + entry.localName);
          }
          options.onEvent = [callback = hooks->engineEvent,
            names = std::move(displayNames)](const vix::engine::Event &event)
          {
            vix::engine::Event shown = event;
            const bool compile = shown.taskId.starts_with("compile:");
            const bool link = shown.taskId.starts_with("link:");
            if (compile || link)
            {
              const std::size_t start = compile ? 8 : 5;
              const auto end = shown.taskId.find(':', start);
              const auto found = names.find(shown.taskId.substr(start, end - start));
              if (found != names.end())
                shown.taskId.replace(start, end - start, found->second);
            }
            callback(shown);
          };
        }
      }
      if (options.onEvent)
      {
        if (sharedPreparation) for (const auto &library : sharedPreparation->libraries)
          for (const auto *execution : {&library.result.preparation.execution, &library.result.execution})
            for (auto event : execution->events)
            {
              const bool compile = event.taskId.starts_with("compile:");
              if (compile || event.taskId.starts_with("link:"))
              {
                const std::size_t begin = compile ? 8 : 5; const auto end = event.taskId.find(':', begin);
                const auto local = event.taskId.substr(begin, end - begin);
                const auto entry = std::find_if(backend.verified->graph.resolvedTargets.begin(), backend.verified->graph.resolvedTargets.end(),
                    [&](const auto &node) { return node.packageNodeId == library.owner && node.localName == local; });
                if (entry != backend.verified->graph.resolvedTargets.end()) event.taskId.replace(begin, end - begin, entry->buildName);
              }
              options.onEvent(event);
            }
        for (const auto &event : preparation.execution.events) options.onEvent(event);
      }
      auto completed = vix::engine::Engine{}.execute_native_plan(plan, options, signals);
      auto executed = std::move(completed.execution);
      if (sharedPreparation) for (const auto &library : sharedPreparation->libraries)
        for (const auto *execution : {&library.result.preparation.execution, &library.result.execution})
        {
          executed.taskResults.insert(executed.taskResults.end(), execution->taskResults.begin(), execution->taskResults.end());
          executed.diagnostics.insert(executed.diagnostics.end(), execution->diagnostics.begin(), execution->diagnostics.end());
          executed.tasksRun += execution->tasksRun; executed.tasksSkipped += execution->tasksSkipped;
          executed.diagnosticsComplete = executed.diagnosticsComplete && execution->diagnosticsComplete;
        }
      if (needsPreparation)
      {
        executed.taskResults.insert(executed.taskResults.begin(), preparation.execution.taskResults.begin(), preparation.execution.taskResults.end());
        executed.diagnostics.insert(executed.diagnostics.begin(), preparation.execution.diagnostics.begin(), preparation.execution.diagnostics.end());
        executed.tasksRun += preparation.execution.tasksRun; executed.tasksSkipped += preparation.execution.tasksSkipped;
      }
      std::vector<NativeTestObservation> compileObservations;
      if (compileTest)
        for (const auto &item : executed.taskResults)
          if (plan.compilerChecks.contains(item.taskId))
          {
            NativeTestObservation observed;
            observed.name = compileTest->name;
            observed.compileCheck = true;
            observed.compileCheckKind = compileTest->kind;
            observed.acceptedCompileCheck = completed.published && executed.success();
            observed.exitCode = item.exitCode;
            observed.terminatingSignal = item.terminatingSignal;
            observed.processId = item.processId;
            observed.started = item.started;
            observed.evidenceComplete = item.evidenceComplete;
            observed.captureComplete = item.captureComplete;
            observed.stdoutEvidence = item.stdoutEvidence;
            observed.stderrEvidence = item.stderrEvidence;
            observed.errorMessage = item.errorMessage;
            observed.compileCheckFailure = completed.diagnostic;
            observed.timedOut = item.timedOut;
            observed.expectedExitCode = compileTest->expectedExitCode;
            compileObservations.push_back(std::move(observed));
          }
      if (!completed.published)
      {
        diagnostic = std::move(completed.diagnostic);
        std::string taskStdout, taskStderr;
        for (const auto &taskResult : executed.taskResults)
        {
          taskStdout += taskResult.stdoutEvidence;
          taskStderr += taskResult.stderrEvidence;
          if (taskResult.state == vix::engine::BuildTaskState::Failed)
          {
            diagnostic += "; " + taskResult.taskId + " exited " +
                std::to_string(taskResult.exitCode);
            if (!taskResult.stderrEvidence.empty())
              diagnostic += ": " + taskResult.stderrEvidence;
            else if (!taskResult.output.empty())
              diagnostic += ": " + taskResult.output;
          }
        }
        auto failed = failure(std::move(diagnostic), executed.exitCode == 0 ? 1 : executed.exitCode,
            executed.status == vix::engine::ExecutionStatus::Cancelled ?
              NativeDevelopmentErrorCode::process_execution_failure :
              NativeDevelopmentErrorCode::build_failure,
            std::nullopt, std::move(taskStdout));
        failed.cancelled = executed.status == vix::engine::ExecutionStatus::Cancelled;
        failed.stderrOutput = std::move(taskStderr);
        if (!compileObservations.empty())
        {
          failed.code = NativeDevelopmentErrorCode::process_execution_failure;
          failed.exitCode = failed.cancelled ? 130 : 1;
          failed.testObservations = std::move(compileObservations);
        }
        return failed;
      }

      std::ostringstream output;
      for (const auto &taskResult : executed.taskResults)
      {
        if (!taskResult.stdoutEvidence.empty()) output << taskResult.stdoutEvidence;
        if (!taskResult.stderrEvidence.empty()) output << taskResult.stderrEvidence;
      }
      auto result = success(output.str());
      result.environment = std::move(selectedEnvironment);
      if (plan.tasks.empty() && executed.tasksRun == 0 && preparation.execution.tasksRun == 0 && std::none_of(plan.configuredHeaders.begin(), plan.configuredHeaders.end(),
          [](const auto &header) { return header.written; }) &&
          std::none_of(plan.configuredSources.begin(), plan.configuredSources.end(), [](const auto &source) { return source.written; }))
        result.upToDateTarget = target.value_or(std::string{});
      result.buildConfiguration = plan.configurationIdentity;
      if (target)
      {
        const auto artifact = std::find_if(plan.artifacts.begin(), plan.artifacts.end(),
            [&](const auto &candidate) { return candidate.target == *target; });
        if (artifact != plan.artifacts.end()) result.artifactPath = artifact->path;
      }
      result.artifacts = std::move(plan.artifacts);
      result.emittedArtifacts = std::move(completed.emittedArtifacts);
      result.testObservations = std::move(compileObservations);
      return result;
    }
  } // namespace

  NativeDevelopmentResult build_native_project(const fs::path &root,
                                               const std::optional<std::string> &target, int jobs, std::string_view preset,
                                               AcquisitionMode mode, const NativeDevelopmentHooks *hooks,
                                               vix::engine::SanitizerMode diagnosticMode, bool clean,
                                               const vix::engine::native::NativeBuildControls *controls, std::string_view targetTriple, const fs::path &sysroot)
  {
    if (const auto error = native_link_environment_error()) return *error;
    const auto platform = targetTriple.empty() ? vix::engine::native::native_host_source_platform() :
        vix::engine::native::native_source_platform_from_compiler_target(targetTriple);
    const auto backend = select_native_backend(root, mode, hooks, std::nullopt, &platform);
    if (backend.error) return *backend.error;
    if (backend.engine)
      return build_native_with_engine(root, target, jobs, preset, diagnosticMode, clean, backend, hooks, {}, nullptr, controls, targetTriple, sysroot);
    if (!sysroot.empty())
      return failure("native sysroot selection requires the native Engine backend", 2, NativeDevelopmentErrorCode::build_failure);
    if (!targetTriple.empty())
      return failure("native -p/--platform requires the native Engine backend", 2, NativeDevelopmentErrorCode::build_failure);
    if (controls && !controls->empty())
      return failure("native emission and temporary tool arguments require a compatible native Engine backend; external CMake retains its authority", 2,
          NativeDevelopmentErrorCode::build_failure);
    std::string diagnostic;
    NativeDevelopmentErrorCode errorCode{NativeDevelopmentErrorCode::project_error};
    auto prepared = prepare(root, mode, preset, diagnosticMode, diagnostic, errorCode, hooks,
                            clean, backend.verified ? &*backend.verified : nullptr);
    if (!prepared)
    {
      auto result = failure(std::move(diagnostic), 1, errorCode);
      result.compatibilityReason = backend.compatibilityReason;
      return result;
    }
    auto result = build_prepared(*prepared, target, jobs, hooks);
    result.compatibilityReason = backend.compatibilityReason;
    return result;
  }

  NativeDevelopmentResult build_native_runnable_project(const fs::path &root,
                                                        const std::optional<std::string> &target,
                                                        std::string_view preset, AcquisitionMode mode,
                                                        const NativeDevelopmentHooks *hooks,
                                                        vix::engine::SanitizerMode diagnosticMode)
  {
    if (const auto error = native_link_environment_error()) return *error;
    const auto backend = select_native_backend(root, mode, hooks);
    if (backend.error) return *backend.error;
    std::optional<std::string> selectedName = target;
    if (!selectedName)
    {
      const auto parsedRoot = backend.verified ? ParseResult<NativeProject>{} :
          parse_native_manifest_file(root / "vix.toml");
      const auto *rootProject = backend.verified ? &backend.verified->project :
          parsedRoot.value ? &*parsedRoot.value : nullptr;
      if (!rootProject)
        return failure("native root manifest is invalid", 2,
                       NativeDevelopmentErrorCode::project_error);
      std::vector<std::string> rootExecutables;
      for (const auto &candidate : rootProject->targets)
        if (candidate.kind == TargetKind::executable)
          rootExecutables.push_back(candidate.name);
      if (rootExecutables.empty() && backend.verified && backend.verified->workspace)
        rootExecutables = runnable_names(*backend.verified);
      if (rootExecutables.size() != 1)
        return failure(backend.verified && backend.verified->workspace ?
            "native Run requires one unambiguous workspace executable target" :
            "native Run requires one unambiguous root executable target", 2,
            rootExecutables.empty() ? NativeDevelopmentErrorCode::target_not_runnable :
                                      NativeDevelopmentErrorCode::target_ambiguous);
      selectedName = rootExecutables.front();
    }
    if (backend.engine)
    {
      const auto runnable = runnable_names(*backend.verified);
      std::optional<std::string> selected = selectedName;
      if (!selected)
        return failure("native Run target is unavailable", 2,
                       NativeDevelopmentErrorCode::target_not_runnable);
      if (std::find(runnable.begin(), runnable.end(), *selected) == runnable.end())
        return failure("selected native target is not an executable: " + *selected, 2,
                       NativeDevelopmentErrorCode::target_not_runnable);
      auto result = build_native_with_engine(root, selected, 0, preset, diagnosticMode, false, backend, hooks);
      return result;
    }
    std::string preparationDiagnostic;
    NativeDevelopmentErrorCode errorCode{NativeDevelopmentErrorCode::project_error};
    auto prepared = prepare(root, mode, preset, diagnosticMode, preparationDiagnostic, errorCode,
                            hooks, false, backend.verified ? &*backend.verified : nullptr);
    if (!prepared)
    {
      auto result = failure(std::move(preparationDiagnostic), 1, errorCode);
      result.compatibilityReason = backend.compatibilityReason;
      return result;
    }
    auto selected = selectedName ? project::select_runnable_target_by_name(*prepared->snapshot, *selectedName)
                           : project::select_default_runnable_target(*prepared->snapshot);
    if (!selected.success())
      return failure("run target selection failed: " + std::string{project::to_string(*selected.error)}, 2,
                     target_error_code(selected.error), selected.error);
    if (prepared->snapshotFromCache)
    {
      const auto cachedArtifacts = project::artifacts_for_target(*prepared->snapshot, selected.target->id);
      std::error_code artifactError;
      const bool cachedArtifactMissing = cachedArtifacts.empty() ||
        (cachedArtifacts.size() == 1 &&
         (!fs::is_regular_file(cachedArtifacts.front().path, artifactError) || artifactError));
      if (cachedArtifactMissing)
      {
        const auto refreshed = project::cmake::load_cmake_target_snapshot(
            {prepared->sourceRoot, project::ProjectSystem::cmake}, {prepared->buildRoot, std::nullopt});
        if (!refreshed.success())
          return failure("cached TargetArtifact metadata was invalid and could not be refreshed", 1,
                         NativeDevelopmentErrorCode::artifact_unavailable);
        prepared->snapshot = *refreshed.snapshot;
        prepared->snapshot->project.root = prepared->projectRoot;
        prepared->snapshotFromCache = false;
        selected = selectedName ? project::select_runnable_target_by_name(*prepared->snapshot, *selectedName)
                          : project::select_default_runnable_target(*prepared->snapshot);
        if (!selected.success())
          return failure("run target selection failed after refreshing configured metadata", 2,
                         target_error_code(selected.error), selected.error);
      }
    }
    auto built = build_prepared(*prepared, selected.target->name, 0, hooks, true);
    built.compatibilityReason = backend.compatibilityReason;
    if (!built.success())
      return built;
    const auto rebuiltTarget = project::select_runnable_target_by_name(
        *prepared->snapshot, selected.target->name);
    if (!rebuiltTarget.success())
      return failure("selected runnable target disappeared from build snapshot", 1,
                     target_error_code(rebuiltTarget.error), rebuiltTarget.error);
    const auto targetArtifacts = project::artifacts_for_target(*prepared->snapshot, rebuiltTarget.target->id);
    // A launch-only hook observes a real CMake build. Companion artifacts
    // (for example MSVC debug files) must use the existing nameOnDisk resolver.
    const bool injectedBuild = hooks && (hooks->configure || hooks->build);
    fs::path artifactPath;
    if (injectedBuild)
    {
      if (targetArtifacts.size() != 1)
        return failure("runnable target must have exactly one observed TargetArtifact", 1,
                       NativeDevelopmentErrorCode::artifact_unavailable);
      artifactPath = targetArtifacts.front().path;
    }
    else if (targetArtifacts.size() == 1)
    {
      artifactPath = targetArtifacts.front().path;
    }
    else
    {
      const auto artifact = project::cmake::resolve_runnable_artifact(
          {prepared->sourceRoot, project::ProjectSystem::cmake},
          {prepared->buildRoot, std::nullopt}, rebuiltTarget.target->id);
      if (!artifact.success())
        return failure("selected runnable target has no configured TargetArtifact", 1,
                       NativeDevelopmentErrorCode::artifact_unavailable);
      const auto selectedArtifact = std::find_if(targetArtifacts.begin(), targetArtifacts.end(),
          [&](const auto &item) { return item.path == *artifact.artifact; });
      if (selectedArtifact == targetArtifacts.end())
        return failure("configured runnable artifact is absent from ProjectSnapshot", 1,
                       NativeDevelopmentErrorCode::artifact_unavailable);
      artifactPath = selectedArtifact->path;
    }
    if (!injectedBuild)
    {
      if (!snapshot_cache_is_under_backend(artifactPath, prepared->buildRoot))
        return failure("configured TargetArtifact is outside the Vix-owned backend directory", 1,
                       NativeDevelopmentErrorCode::artifact_unavailable);
      std::error_code artifactError;
      if (!fs::is_regular_file(artifactPath, artifactError) || artifactError)
        return failure("configured TargetArtifact is missing after backend freshness check", 1,
                       NativeDevelopmentErrorCode::artifact_unavailable);
    }
    auto result = built;
    result.buildConfiguration = prepared->configurationEvidence;
    result.artifactPath = std::move(artifactPath);
    result.compatibilityReason = backend.compatibilityReason;
    return result;
  }

  NativeDevelopmentResult run_native_project(const fs::path &root,
                                             const std::optional<std::string> &target, const std::vector<std::string> &arguments,
                                             std::string_view preset, AcquisitionMode mode,
                                             const NativeDevelopmentHooks *hooks,
                                             vix::engine::SanitizerMode diagnosticMode,
                                             const fs::path &runtimeWorkingDirectory)
  {
    auto prepared = build_native_runnable_project(root, target, preset, mode, hooks, diagnosticMode);
    if (!prepared.success() || !prepared.artifactPath)
      return prepared.success()
          ? failure("selected runnable target has no configured TargetArtifact", 1,
                    NativeDevelopmentErrorCode::artifact_unavailable)
          : prepared;
    const auto executableBytes = prepared.artifactPath->u8string();
    std::vector<std::string> argv{std::string{executableBytes.begin(), executableBytes.end()}};
    argv.insert(argv.end(), arguments.begin(), arguments.end());
    auto command = execution_command(argv,
        runtimeWorkingDirectory.empty() ? root : runtimeWorkingDirectory, diagnosticMode);
    const auto artifact = std::find_if(prepared.artifacts.begin(), prepared.artifacts.end(),
        [&](const auto &candidate) { return candidate.path == *prepared.artifactPath; });
    const bool managedRuntime = prepared.environment.has_value() ||
        (artifact != prepared.artifacts.end() && !artifact->runtimeLibraryDirectories.empty());
    std::string runtimeIssue;
    if (prepared.environment && !vix::engine::native::prepare_native_tool_runtime_environment(command,
        vix::engine::native::native_host_source_platform().operatingSystem, *prepared.environment, runtimeIssue))
      return failure(runtimeIssue, 1, NativeDevelopmentErrorCode::process_execution_failure);
    if (artifact != prepared.artifacts.end() && !vix::engine::native::prepare_native_runtime_environment(command,
        vix::engine::native::native_host_source_platform().operatingSystem, artifact->runtimeLibraryDirectories, runtimeIssue))
      return failure(runtimeIssue, 1, NativeDevelopmentErrorCode::process_execution_failure);
    if (hooks && hooks->launch && !hooks->launchCommand && managedRuntime)
      return failure("native runtime libraries require an environment-aware launchCommand hook", 1,
          NativeDevelopmentErrorCode::process_execution_failure);
    if (hooks && (hooks->launchCommand || hooks->launch))
    {
      auto execution = hooks->launchCommand ? hooks->launchCommand(command, diagnosticMode) :
          hooks->launch(argv, command.workingDirectory, diagnosticMode);
      execution.output = std::move(prepared.output);
      execution.stderrOutput = std::move(prepared.stderrOutput);
      execution.captureComplete = execution.captureComplete && prepared.captureComplete;
      execution.compatibilityReason = std::move(prepared.compatibilityReason);
      return execution;
    }
    if (hooks && hooks->execute && !hooks->executeCommand && managedRuntime)
      return failure("native runtime libraries require an environment-aware executeCommand hook", 1,
          NativeDevelopmentErrorCode::process_execution_failure);
    if (!hooks || (!hooks->execute && !hooks->executeCommand))
    {
      command.mergeStdErr = false;
      const auto observed = vix::engine::process::observe(command);
      // The hook-less API is bounded capture-only. Interactive command callers
      // supply launch above and own incremental forwarding and presentation.
      prepared.exitCode = observed.exitCode;
      prepared.runtimeProcessId = observed.processId;
      prepared.terminatingSignal = observed.terminatingSignal;
      prepared.output += observed.stdoutEvidence;
      prepared.stderrOutput += observed.stderrEvidence;
      prepared.captureComplete = prepared.captureComplete && observed.captureComplete && observed.evidenceComplete;
      prepared.diagnostic = observed.errorMessage;
      prepared.code = observed.started && observed.errorMessage.empty() ? NativeDevelopmentErrorCode::none :
          NativeDevelopmentErrorCode::process_execution_failure;
      return prepared;
    }
    const auto execution = [&]() -> vix::engine::process::Result {
      if (hooks->executeCommand)
      {
        const auto result = hooks->executeCommand(command, diagnosticMode);
        return {result.success, result.exitCode, {}, result.output, result.diagnostic, !result.output.empty()};
      }
      return execute(std::move(argv), command.workingDirectory, hooks, diagnosticMode);
    }();
    std::string output = prepared.output;
    output += execution.output;
    const int exitCode = execution.success() ? execution.exitCode : (execution.exitCode == 0 ? 1 : execution.exitCode);
    const std::string executionDiagnostic = execution.errorMessage.empty() && exitCode != 0
                                       ? "program execution failed with exit code " + std::to_string(exitCode)
                                       : execution.errorMessage;
    if (exitCode == 0)
      return success(std::move(output));
    return failure(executionDiagnostic, exitCode, NativeDevelopmentErrorCode::process_execution_failure,
                   std::nullopt, std::move(output));
  }

  NativeDevelopmentResult test_native_project(const fs::path &root,
                                              const std::optional<std::string> &testName, bool listOnly,
                                              const std::vector<std::string> &extraCtestArguments, std::string_view testPattern,
                                              std::string_view preset, AcquisitionMode mode,
                                              const NativeDevelopmentHooks *hooks,
                                              vix::engine::SanitizerMode diagnosticMode,
                                              bool failFast, int parallelJobs,
                                              std::string_view targetTriple, const fs::path &sysroot)
  {
    // Native test registration belongs to vix.toml for either build backend.
    // Only external CMake projects delegate test execution to CTest.
    const auto targetPlatform = targetTriple.empty() ? vix::engine::native::native_host_source_platform() :
        vix::engine::native::native_source_platform_from_compiler_target(targetTriple);
    if (!targetTriple.empty())
      if (const auto issue = vix::engine::native::gnu_native_target_capability_issue(targetPlatform, {}, diagnosticMode); !issue.empty())
        return failure(issue, 2, NativeDevelopmentErrorCode::invalid_test_registration);
    NativeDevelopmentResult sourceError;
    auto sources = load_native_sources(root, hooks, sourceError, &targetPlatform);
    if (!sources)
    {
      if (!sourceError.cancelled) sourceError.code = NativeDevelopmentErrorCode::invalid_test_registration;
      return sourceError;
    }
    const auto validation = validate_native_project(sources->project);
    if (!validation.valid())
      return failure(validation.issues.front().message, 2, NativeDevelopmentErrorCode::invalid_test_registration);
    std::string diagnostic;
    NativeDevelopmentErrorCode lockError{NativeDevelopmentErrorCode::project_error};
    const auto lockDigest = vix::engine::sha256_file(root / "vix.lock");
    if (!read_lock(root, sources->project, diagnostic, lockError))
      return failure(std::move(diagnostic), 2, lockError);
    sources->configurationInputs.push_back({root / "vix.lock", lockDigest.value_or(""), !lockDigest.has_value()});
    const auto testProjectName = sources->project.name;
    std::vector<TestRegistration> registrations;
    std::map<std::string, fs::path> workingDirectories;
    if (sources->workspace)
      for (const auto &member : sources->workspace->projects)
        for (const auto &test : member.project.tests)
        {
          const auto name = vix::engine::native::workspace_qualified_name(member.member, test.name);
          const auto targetName = test.target.empty() ? std::string{} :
              vix::engine::native::workspace_qualified_name(member.member, test.target);
          auto registration = test;
          registration.name = name;
          registration.target = targetName;
          for (auto &reference : registration.artifactArguments)
            reference.target = vix::engine::native::workspace_qualified_name(member.member, reference.target);
          registrations.push_back(std::move(registration));
          workingDirectories.emplace(name, member.root);
        }
    else
    {
      registrations = sources->project.tests;
      for (const auto &test : registrations) workingDirectories.emplace(test.name, root);
    }
    const bool internalFailFastArguments = extraCtestArguments ==
      std::vector<std::string>{"--stop-on-failure", "--parallel", "1"};
    if (!extraCtestArguments.empty() && (!failFast || !internalFailFastArguments))
      return failure("CTest-specific arguments are available only for external CMake projects", 2);

    if (registrations.empty())
      return testName ? failure("test registration was not found", 2,
                                NativeDevelopmentErrorCode::test_not_found)
                      : success("No tests registered.\n");
    if (testName && std::none_of(registrations.begin(), registrations.end(),
          [&](const auto &test) { return test.name == *testName; }))
      return failure("test registration was not found", 2,
                     NativeDevelopmentErrorCode::test_not_found);
    std::optional<std::regex> selectedPattern;
    if (!testPattern.empty())
    {
      try { selectedPattern.emplace(std::string{testPattern}); }
      catch (const std::regex_error &)
      { return failure("invalid test selection pattern", 2); }
    }
    std::vector<const TestRegistration *> selected;
    for (const auto &test : registrations)
    {
      if (testName && test.name != *testName) continue;
      if (selectedPattern && !std::regex_search(test.name, *selectedPattern)) continue;
      selected.push_back(&test);
    }
    if (listOnly)
    {
      std::string names;
      for (const auto *test : selected) names += test->name + "\n";
      return success(std::move(names));
    }
    if (selected.empty())
      return success("No tests matched the selected filter.\n");

    const auto eligible = vix::engine::native::select_native_tests(selected, vix::engine::native::native_host_source_platform());
    if (!eligible.valid()) return failure(eligible.issue, 2, NativeDevelopmentErrorCode::invalid_test_registration);
    std::vector<std::string> excludedTests;
    for (const auto index : eligible.excluded) excludedTests.push_back(selected[index]->name);
    std::vector<const TestRegistration *> active;
    active.reserve(eligible.selected.size());
    for (const auto index : eligible.selected) active.push_back(selected[index]);
    selected = std::move(active);
    if (selected.empty())
    {
      auto unavailable = success("No tests are eligible for this native execution host.\n");
      unavailable.exitCode = 77; unavailable.testProjectName = testProjectName;
      unavailable.platformExcludedTests = std::move(excludedTests);
      return unavailable;
    }

    if (diagnosticMode != vix::engine::SanitizerMode::None &&
        std::any_of(selected.begin(), selected.end(), [](const auto *test) { return !test->runner.empty() || !test->command.empty(); }))
      return failure("native test runners require a configuration without a sanitizer; runner instrumentation and report provenance are not established", 2,
          NativeDevelopmentErrorCode::invalid_test_registration);

    const bool requiresBuild = std::any_of(selected.begin(), selected.end(), [](const auto *test) {
      return !test->target.empty() || !test->artifactArguments.empty();
    });
    if (!requiresBuild && (!targetTriple.empty() || !sysroot.empty()))
      return failure("native test toolchain selection requires target artifacts; host-only commands have no target build", 2,
          NativeDevelopmentErrorCode::invalid_test_registration);
    if (!targetTriple.empty() && std::any_of(selected.begin(), selected.end(), [](const auto *test) {
          return test->kind == NativeTestKind::run && test->runner.empty() && test->command.empty();
        }))
      return failure("an explicit native test platform requires a declared host runner; use --platform native for direct host tests", 2,
          NativeDevelopmentErrorCode::invalid_test_registration);
    if (requiresBuild)
      if (const auto error = native_link_environment_error()) return *error;

    if (hooks && hooks->execute && !hooks->executeCommand &&
        std::any_of(selected.begin(), selected.end(), [](const auto *test) { return !test->environment.empty(); }))
      return failure("test environment overrides require a structured execution hook", 2,
          NativeDevelopmentErrorCode::invalid_test_registration);
    if (hooks && (hooks->execute || hooks->executeCommand) &&
        std::any_of(selected.begin(), selected.end(), [](const auto *test) {
          return test->kind != NativeTestKind::run || test->expectedExitCode != 0 || test->skipExitCode || (test->timeout && test->timeout->count() > 0);
        }))
      return failure("test time limits and expected exit codes require Engine-owned process execution", 2,
          NativeDevelopmentErrorCode::invalid_test_registration);

    std::map<std::string, fs::path> artifacts;
    std::map<std::string, std::vector<fs::path>> runtimeDirectories;
    std::optional<vix::engine::native::NativeToolchainEnvironment> testEnvironment;
    std::string compatibilityReason;
    NativeBackendDecision backend;
    if (requiresBuild)
    {
      backend = select_native_backend(root, mode, hooks, std::move(sources));
      if (backend.error) return *backend.error;
    }
    if (requiresBuild && !backend.engine && std::any_of(selected.begin(), selected.end(), [](const auto *test) { return !test->command.empty(); }))
      return failure("test commands require the native Engine backend", 2, NativeDevelopmentErrorCode::invalid_test_registration);
    if (requiresBuild && !backend.engine && (!targetTriple.empty() || !sysroot.empty()))
      return failure("native test platform and sysroot selection require the Engine backend", 2,
          NativeDevelopmentErrorCode::invalid_test_registration);
    const int buildJobs = failFast ? 1 : parallelJobs;
    std::vector<NativeTestObservation> compileObservations;
    bool compileFailed = false;
    if (std::any_of(selected.begin(), selected.end(), [](const auto *test) {
          return test->kind != NativeTestKind::run;
        }))
    {
      if (!backend.engine)
        return failure("compiler checks require the native Engine backend", 2,
            NativeDevelopmentErrorCode::invalid_test_registration);
      // Compiler checks are part of test preparation, like building runnable
      // tests. Each uses the same locked native plan and owned Engine process;
      // runnable tests retain their existing parallel execution policy below.
      for (const auto *test : selected)
      {
        if (test->kind == NativeTestKind::run) continue;
        auto checked = build_native_with_engine(root, test->target, buildJobs, preset, diagnosticMode,
            false, backend, hooks, {}, test, nullptr, targetTriple, sysroot);
        if (checked.cancelled || checked.testObservations.empty()) return checked;
        compileFailed = compileFailed || !checked.success();
        for (auto &item : checked.testObservations) compileObservations.push_back(std::move(item));
        if (compileFailed && failFast) break;
      }
      selected.erase(std::remove_if(selected.begin(), selected.end(), [](const auto *test) {
          return test->kind != NativeTestKind::run;
        }), selected.end());
      if (selected.empty() || (compileFailed && failFast))
      {
        auto checked = success();
        checked.testProjectName = testProjectName;
        checked.platformExcludedTests = std::move(excludedTests);
        checked.testObservations = std::move(compileObservations);
        if (compileFailed)
        {
          checked.exitCode = 1;
          checked.code = NativeDevelopmentErrorCode::process_execution_failure;
        }
        return checked;
      }
    }
    const auto testDependencies = vix::engine::native::make_native_test_dependencies(selected);
    if (!testDependencies.valid())
      return failure(testDependencies.issue, 2, NativeDevelopmentErrorCode::invalid_test_registration);
    if (backend.engine || !requiresBuild)
    {
      std::set<std::string> roots;
      for (const auto *test : selected)
      {
        if (!test->target.empty()) roots.insert(test->target);
        for (const auto &reference : test->artifactArguments) roots.insert(reference.target);
      }
      if (!roots.empty())
      {
        auto built = build_native_with_engine(root, std::nullopt, buildJobs, preset, diagnosticMode,
            false, backend, hooks, roots, nullptr, nullptr, targetTriple, sysroot);
        if (built.cancelled) { built.exitCode = 130; return built; }
        if (!built.success()) { built.exitCode = 2; return built; }
        testEnvironment = std::move(built.environment);
        for (const auto &artifact : built.artifacts)
          if (roots.contains(artifact.target))
          {
            artifacts.emplace(artifact.target, artifact.path);
            runtimeDirectories.emplace(artifact.target, artifact.runtimeLibraryDirectories);
          }
        if (artifacts.size() != roots.size())
          return failure("registered test or artifact argument target has no available artifact", 2, NativeDevelopmentErrorCode::artifact_unavailable);
      }
    }
    else
    {
      if (std::any_of(selected.begin(), selected.end(), [](const auto *test) { return !test->artifactArguments.empty(); }))
        return failure("test artifact arguments require the native Engine backend", 2, NativeDevelopmentErrorCode::invalid_test_registration);
      for (const auto *test : selected)
      {
        if (artifacts.contains(test->target)) continue;
        auto built = build_native_runnable_project(root, test->target, preset, mode,
                                                    hooks, diagnosticMode);
        if (built.cancelled)
        {
          built.exitCode = 130;
          return built;
        }
        if (!built.success() || !built.artifactPath)
        {
          built.exitCode = 2;
          if (built.success())
          {
            built.code = NativeDevelopmentErrorCode::artifact_unavailable;
            built.diagnostic = "registered test target has no executable artifact";
          }
          return built;
        }
        artifacts.emplace(test->target, *built.artifactPath);
        if (!built.compatibilityReason.empty()) compatibilityReason = built.compatibilityReason;
      }
    }

    vix::engine::Options options;
    options.projectDir = fs::absolute(root).lexically_normal();
    options.buildDir = options.projectDir / ".vix" / "build";
    options.jobs = failFast ? 1 : parallelJobs;
    options.stopOnFirstFailure = failFast;
    options.forwardInterrupts = true;
    if (hooks) options.stopRequested = hooks->stopRequested;
    std::vector<std::string> taskIds;
    taskIds.reserve(selected.size());
    for (std::size_t index = 0; index < selected.size(); ++index)
    {
      std::ostringstream id;
      id << "test:" << std::setw(8) << std::setfill('0') << index;
      taskIds.push_back(id.str());
      vix::engine::BuildTask task;
      task.id = taskIds.back();
      const auto executable = selected[index]->command.empty() ? artifacts.at(selected[index]->target) : fs::path{};
      auto invocation = vix::engine::native::resolve_native_test_invocation(*selected[index], executable, artifacts);
      if (!invocation.valid()) return failure(std::move(invocation.issue), 2, NativeDevelopmentErrorCode::artifact_unavailable);
      auto command = execution_command(std::move(invocation.arguments),
                                       workingDirectories.at(selected[index]->name), diagnosticMode,
                                       selected[index]->environment);
      std::string toolRuntimeIssue;
      if (testEnvironment && !vix::engine::native::prepare_native_tool_runtime_environment(command,
          vix::engine::native::native_host_source_platform().operatingSystem, *testEnvironment, toolRuntimeIssue))
        return failure(toolRuntimeIssue, 2, NativeDevelopmentErrorCode::process_execution_failure);
      if (testEnvironment && hooks && hooks->execute && !hooks->executeCommand)
        return failure("native developer environment requires an environment-aware executeCommand hook", 2,
            NativeDevelopmentErrorCode::process_execution_failure);
      if (const auto runtime = runtimeDirectories.find(selected[index]->target); runtime != runtimeDirectories.end())
      {
        if (!targetTriple.empty() && !runtime->second.empty())
          return failure("cross test runtime libraries require an explicit target deployment contract; host loader paths cannot carry target libraries", 2,
              NativeDevelopmentErrorCode::process_execution_failure);
        std::string runtimeIssue;
        if (!vix::engine::native::prepare_native_runtime_environment(command,
            vix::engine::native::native_host_source_platform().operatingSystem, runtime->second, runtimeIssue))
          return failure(runtimeIssue, 2, NativeDevelopmentErrorCode::process_execution_failure);
        if (!runtime->second.empty() && hooks && hooks->execute && !hooks->executeCommand)
          return failure("native runtime libraries require an environment-aware executeCommand hook", 2,
              NativeDevelopmentErrorCode::process_execution_failure);
      }
      task.command = std::move(command.argv);
      task.environment = std::move(command.environment);
      task.inheritEnvironment = command.inheritEnvironment;
      task.workingDirectory = workingDirectories.at(selected[index]->name);
      task.expectedExitCode = selected[index]->expectedExitCode;
      task.alternateExitCode = selected[index]->skipExitCode;
      for (const auto dependency : testDependencies.dependencies[index]) task.deps.push_back(taskIds.at(dependency));
      task.timeout = selected[index]->timeout.value_or(std::chrono::milliseconds{0});
      options.tasks.push_back(std::move(task));
    }
    if (hooks && hooks->testPlanReady) hooks->testPlanReady(selected.size());
    if (hooks && hooks->engineEvent)
    {
      std::map<std::string, std::string> names;
      if (!hooks->showInternalTaskIdentities)
        for (std::size_t index = 0; index < selected.size(); ++index)
          names.emplace(taskIds[index], selected[index]->name);
      options.onEvent = [callback = hooks->engineEvent, names = std::move(names)](
          const vix::engine::Event &event)
      {
        auto shown = event;
        if (const auto found = names.find(shown.taskId); found != names.end())
          shown.taskId = "test:" + found->second;
        callback(shown);
      };
    }
    if (hooks && (hooks->execute || hooks->executeCommand))
    {
      options.jobs = 1; // Injected test hooks are not assumed thread-safe.
      options.taskExecutor = [hooks, diagnosticMode](vix::engine::BuildTask &task)
      {
        vix::engine::process::Command command;
        command.argv = task.command;
        command.workingDirectory = task.workingDirectory;
        command.environment = task.environment;
        command.inheritEnvironment = task.inheritEnvironment;
        const auto observed = hooks->executeCommand ? hooks->executeCommand(command, diagnosticMode) :
            hooks->execute(task.command, task.workingDirectory, diagnosticMode);
        vix::engine::BuildTaskResult result;
        result.taskId = task.id;
        result.started = true;
        result.exitCode = observed.exitCode;
        result.stdoutEvidence = observed.output;
        result.stderrEvidence = observed.diagnostic;
        result.state = observed.success && observed.exitCode == 0 ?
          vix::engine::BuildTaskState::Done : vix::engine::BuildTaskState::Failed;
        return result;
      };
    }
    const auto executed = vix::engine::Engine{}.execute(options);
    NativeDevelopmentResult result = success();
    result.testProjectName = testProjectName;
    result.platformExcludedTests = std::move(excludedTests);
    result.compatibilityReason = std::move(compatibilityReason);
    std::map<std::string, const vix::engine::BuildTaskResult *> byId;
    for (const auto &item : executed.taskResults) byId.emplace(item.taskId, &item);
    bool incomplete = executed.status == vix::engine::ExecutionStatus::Unsupported;
    bool failed = compileFailed;
    bool allSkipped = !selected.empty() && compileObservations.empty();
    for (std::size_t index = 0; index < selected.size(); ++index)
    {
      const auto found = byId.find(taskIds[index]);
      if (found == byId.end()) continue; // Unscheduled after --fail-fast.
      const auto &item = *found->second;
      NativeTestObservation observation;
      observation.name = selected[index]->name;
      observation.exitCode = item.exitCode;
      observation.terminatingSignal = item.terminatingSignal;
      observation.processId = item.processId;
      observation.started = item.started;
      observation.evidenceComplete = item.evidenceComplete;
      observation.captureComplete = item.captureComplete;
      observation.stdoutEvidence = item.stdoutEvidence;
      observation.stderrEvidence = item.stderrEvidence;
      observation.errorMessage = item.errorMessage;
      observation.timedOut = item.timedOut;
      observation.expectedExitCode = selected[index]->expectedExitCode;
      observation.skipped = item.started && item.evidenceComplete && item.captureComplete && item.errorMessage.empty() &&
          !item.timedOut && item.terminatingSignal == 0 &&
          vix::engine::native::native_test_exit_is_skipped(*selected[index], item.exitCode);
      allSkipped = allSkipped && observation.skipped;
      result.captureComplete = result.captureComplete && item.captureComplete;
      incomplete = incomplete || !item.started || !item.evidenceComplete ||
                   (!item.captureComplete && !item.timedOut) || !item.errorMessage.empty();
      failed = failed || item.state != vix::engine::BuildTaskState::Done || item.timedOut ||
          item.terminatingSignal != 0 || (item.exitCode != selected[index]->expectedExitCode && !observation.skipped);
      result.testObservations.push_back(std::move(observation));
    }
    if (!failFast && result.testObservations.size() != selected.size()) incomplete = true;
    result.testObservations.insert(result.testObservations.begin(),
        std::make_move_iterator(compileObservations.begin()), std::make_move_iterator(compileObservations.end()));
    if (executed.status == vix::engine::ExecutionStatus::Failed && !failed && !incomplete)
      incomplete = true;
    if (executed.status == vix::engine::ExecutionStatus::Cancelled)
    {
      result.cancelled = true;
      result.exitCode = 130;
      result.code = NativeDevelopmentErrorCode::process_execution_failure;
      return result;
    }
    if (incomplete)
    {
      result.exitCode = 2;
      result.code = NativeDevelopmentErrorCode::process_execution_failure;
      result.diagnostic = "native test process observation was incomplete";
    }
    else if (failed)
    {
      result.exitCode = 1;
      result.code = NativeDevelopmentErrorCode::process_execution_failure;
    }
    else if (allSkipped)
    {
      result.exitCode = 77;
      result.diagnostic = "all selected native run tests were skipped";
    }
    return result;
  }

} // namespace vix::cli::project::native
