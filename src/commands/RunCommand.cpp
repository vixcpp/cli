#include <vix/cli/diagnostics/IssueAdapters.hpp>
/**
 *
 *  @file RunCommand.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 *
 */
#include <vix/cli/commands/RunCommand.hpp>
#include "AdvancedArgumentGroups.hpp"
#include <vix/cli/commands/DiagnosticMode.hpp>
#include <vix/cli/commands/BuildCommand.hpp>
#include "../project/cmake/ExternalConfigurePreset.hpp"
#include <vix/cli/commands/run/RunDetail.hpp>
#include <vix/cli/errors/RawLogDetectors.hpp>
#include <vix/cli/commands/run/detail/RunnableExecutableResolver.hpp>
#include <vix/cli/project/ProjectDiscovery.hpp>
#include <vix/cli/project/NativeProjectCommandDispatch.hpp>
#include <vix/cli/project/TargetSelection.hpp>
#include <vix/cli/project/cmake/CMakeProjectAdapter.hpp>
#include <vix/cli/project/native/NativeDevelopmentRuntime.hpp>
#include <vix/cli/build/BuildContext.hpp>
#include <vix/engine/ExecutionPlanning.hpp>
#include <vix/engine/Watch.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/SanitizerMode.hpp>
#include <vix/cli/Style.hpp>
#include <vix/cli/util/OperationProgress.hpp>
#include <vix/env/Legacy.hpp>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <set>
#include <string>
#include <vector>

#ifndef _WIN32
#include <csignal>
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace vix::cli::style;
namespace fs = std::filesystem;

namespace
{
  using vix::commands::RunCommand::detail::LiveRunResult;
  using vix::commands::RunCommand::detail::Options;

  void present_native_engine_event(const vix::engine::Event &event, std::ostream &output,
                                   std::set<std::string> &announced)
  {
    if (event.kind != vix::engine::EventKind::TaskStarted) return;
    if (event.taskId.starts_with("compile:"))
    {
      const auto end = event.taskId.find(':', 8);
      const auto label = "Compiling " + event.taskId.substr(8,
          end == std::string::npos ? std::string::npos : end - 8);
      if (announced.insert(label).second) vix::cli::style::info(output, label);
    }
    else if (event.taskId.starts_with("link:"))
    {
      const auto label = "Linking " + event.taskId.substr(5);
      if (announced.insert(label).second) vix::cli::style::info(output, label);
    }
  }

  int run_script_mode(Options &opt);
  int run_executable_direct(
      const fs::path &exePath,
      const Options &opt,
      const std::string &failureContext,
      int timeoutSec,
      bool instrumentedBinary = false,
      std::function<bool()> cancelForWatch = {},
      const std::vector<fs::path> &runtimeDirectories = {});
  bool is_executable_file(const fs::path &p);

  enum class RunTargetKind
  {
    Binary,
    Script,
    Project,
    Unknown
  };

  struct RunTarget
  {
    RunTargetKind kind{RunTargetKind::Unknown};
    fs::path path{};
  };

  static int run_normalized_cmake_project(
      const fs::path &projectDir,
      const Options &opt,
      const std::string &requestedName)
  {
    const auto location = vix::cli::project::discover_project(projectDir, opt.projectSystem);
    if (!location.success() ||
        location.location->system != vix::cli::project::ProjectSystem::cmake)
      return -1;

    std::vector<std::string> buildArgs{
        "--dir", location.location->root.string(),
        "--preset", opt.preset,
        "--require-project-metadata",
        "--quiet"};
    if (opt.projectSystem)
      buildArgs.push_back("--backend=" + std::string(vix::cli::project::project_system_name(*opt.projectSystem)));
    if (requestedName.empty())
      buildArgs.push_back("--build-default-runnable");
    for (const auto &argument : opt.cmakeArgs)
    {
      buildArgs.push_back("--cmake");
      buildArgs.push_back(argument);
    }
    if (!requestedName.empty())
    {
      buildArgs.push_back("--build-target");
      buildArgs.push_back(requestedName);
    }
    if (opt.jobs > 0)
    {
      buildArgs.push_back("-j");
      buildArgs.push_back(std::to_string(opt.jobs));
    }
    if (opt.clean)
      buildArgs.push_back("--clean");

    fs::path backendDirectory;
    const int buildCode = vix::commands::BuildCommand::run_internal(buildArgs, &backendDirectory);
    if (buildCode != 0)
      return buildCode;

    if (backendDirectory.empty())
    {
      error("External CMake build did not report its Vix-owned backend directory.");
      return 1;
    }

    const auto projectPreset = vix::cli::project::cmake::resolve_external_configure_preset(
        location.location->root, opt.preset, "Ninja",
        opt.preset == "release" ? "Release" : "Debug");
    if (!projectPreset.error.empty())
    {
      error(projectPreset.error);
      return 2;
    }
    const std::string configuration = opt.preset == "release" ? "Release" :
        projectPreset.preset ? projectPreset.preset->buildType : "Debug";
    const vix::cli::project::cmake::SnapshotRequest snapshotRequest{
        backendDirectory, configuration};

    const auto snapshot = vix::cli::project::cmake::load_cmake_target_snapshot(
        *location.location, snapshotRequest);
    if (!snapshot.success())
    {
      error("Unable to resolve configured run targets (" +
            std::string(vix::cli::project::to_string(*snapshot.error)) + ").");
      return 1;
    }

    const auto selected = requestedName.empty()
        ? vix::cli::project::select_default_runnable_target(*snapshot.snapshot)
        : vix::cli::project::select_runnable_target_by_name(*snapshot.snapshot, requestedName);
    if (!selected.success())
    {
      error("Unable to resolve run target" +
            (requestedName.empty() ? std::string{} : " '" + requestedName + "'") +
            " (" + std::string(vix::cli::project::to_string(*selected.error)) + ").");
      return 1;
    }

    const auto artifact = vix::cli::project::cmake::resolve_runnable_artifact(
        *location.location, snapshotRequest, selected.target->id);
    if (!artifact.success())
    {
      error("Unable to resolve configured runnable artifact (" +
            std::string(vix::cli::project::to_string(*artifact.error)) + ").");
      return 1;
    }
    if (!is_executable_file(*artifact.artifact))
    {
      error("Configured executable artifact is missing or not executable.", vix::cli::diagnostics::Category::runtime, std::cerr, {artifact.artifact->string()});
      return 1;
    }
    return run_executable_direct(
        *artifact.artifact, opt, "Execution failed",
        vix::commands::RunCommand::detail::effective_timeout_sec(opt));
  }


  struct RunProgress
  {
    using Clock = std::chrono::steady_clock;

    bool enabled = false;
    int total = 0;
    int current = 0;
    std::string currentLabel;
    Clock::time_point phaseStart{};

    RunProgress(int totalSteps, bool enableUi)
        : enabled(enableUi), total(totalSteps)
    {
    }

    void phase_start(const std::string &label)
    {
      ++current;
      currentLabel = label;
      phaseStart = Clock::now();

      if (!enabled)
        return;

      std::cout << std::endl;
      info("┏ [" + std::to_string(current) + "/" +
           std::to_string(total) + "] " + label);
    }

    void phase_done(const std::string &label, const std::string &extra = {})
    {
      const auto end = Clock::now();
      const auto ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(end - phaseStart).count();

      if (!enabled)
        return;

      std::string msg =
          "┗ [" + std::to_string(current) + "/" +
          std::to_string(total) + "] " + label;

      if (!extra.empty())
        msg += " - " + extra;

      std::ostringstream oss;
      oss << std::fixed << std::setprecision(2)
          << (static_cast<double>(ms) / 1000.0);

      msg += " (" + oss.str() + "s)";
      success(msg);
    }
  };

  void enable_line_buffered_stdout_for_apps()
  {
#ifndef _WIN32
    ::setenv("VIX_STDOUT_MODE", "line", 1);
#endif
  }

  bool is_executable_file(const fs::path &p)
  {
    std::error_code ec{};
    if (!fs::is_regular_file(p, ec) || ec)
      return false;

#ifdef _WIN32
    return p.extension() == ".exe";
#else
    auto perms = fs::status(p, ec).permissions();
    if (ec)
      return false;

    using pr = fs::perms;
    return (perms & pr::owner_exec) != pr::none ||
           (perms & pr::group_exec) != pr::none ||
           (perms & pr::others_exec) != pr::none;
#endif
  }

  void ensure_mode_env_for_run(const Options &opt)
  {
    const char *cur = vix::env::legacy::getenv("VIX_MODE");
    if (cur && *cur)
      return;

#ifdef _WIN32
    _putenv_s("VIX_MODE", opt.watch ? "dev" : "run");
#else
    ::setenv("VIX_MODE", opt.watch ? "dev" : "run", 1);
#endif
  }

  void apply_docs_env(const Options &opt)
  {
    const bool enabled = opt.docs.has_value() && *opt.docs;

#ifdef _WIN32
    _putenv_s("VIX_DOCS", enabled ? "1" : "0");
#else
    ::setenv("VIX_DOCS", enabled ? "1" : "0", 1);
#endif
  }

  void apply_common_run_environment(Options &opt)
  {
    ensure_mode_env_for_run(opt);
    enable_line_buffered_stdout_for_apps();

    vix::commands::RunCommand::detail::apply_log_env(opt);
    for (const auto &assignment : opt.runEnv)
    {
      const auto equals = assignment.find('=');
      if (equals == std::string::npos || equals == 0)
        continue;

      const std::string key = assignment.substr(0, equals);
      const std::string value = assignment.substr(equals + 1);
#ifdef _WIN32
      _putenv_s(key.c_str(), value.c_str());
#else
      ::setenv(key.c_str(), value.c_str(), 1);
#endif
    }
    apply_docs_env(opt);

#ifndef _WIN32
    ::setenv("VIX_CLI_CLEAR", opt.clearMode.c_str(), 1);
#else
    _putenv_s("VIX_CLI_CLEAR", opt.clearMode.c_str());
#endif
  }

  bool resolve_runtime_cwd(Options &opt, const fs::path &base)
  {
    if (opt.cwd.empty())
      return true;
    fs::path resolved{opt.cwd};
    if (resolved.is_relative())
      resolved = base / resolved;
    resolved = fs::absolute(resolved).lexically_normal();
    std::error_code ec;
    if (!fs::exists(resolved, ec) || ec || !fs::is_directory(resolved, ec) || ec)
    {
      error("Runtime working directory does not exist or is not a directory: " + resolved.string());
      return false;
    }
    opt.cwd = resolved.string();
    return true;
  }

  int run_script_mode(Options &opt)
  {
    if (opt.singleCpp && opt.watch)
      return vix::commands::RunCommand::detail::run_single_cpp_watch(opt);

    if (opt.singleCpp)
    {
      int rc = vix::commands::RunCommand::detail::run_single_cpp(opt);

      if (rc == 130)
      {
        return 130;
      }

      if (rc < 0)
        return -rc;

      return rc;
    }

    return 1;
  }

  int run_executable_direct(
      const fs::path &exePath,
      const Options &opt,
      const std::string &failureContext,
      [[maybe_unused]] int timeoutSec,
      [[maybe_unused]] bool instrumentedBinary,
      std::function<bool()> cancelForWatch,
      const std::vector<fs::path> &runtimeDirectories)
  {
    std::string runCmd = vix::commands::RunCommand::detail::quote(exePath.string());
    runCmd += vix::commands::RunCommand::detail::join_quoted_args_local(opt.runArgs);
    runCmd = vix::commands::RunCommand::detail::wrap_with_cwd_if_needed(opt, runCmd);

    const bool useSanRuntime =
        instrumentedBinary ||
        vix::commands::RunCommand::detail::want_any_sanitizer(
            opt.diagnosticMode);

    vix::commands::RunCommand::detail::RuntimeLaunch launch;
    launch.arguments.push_back(fs::absolute(exePath).string());
    launch.arguments.insert(launch.arguments.end(), opt.runArgs.begin(), opt.runArgs.end());
    launch.cwd = vix::commands::RunCommand::detail::normalize_cwd_if_needed(opt.cwd);
    launch.verboseEvidence = opt.verbose;
    launch.diagnosticMode = opt.diagnosticMode;
    for (const auto &directory : runtimeDirectories)
    {
      const auto bytes = directory.u8string();
      launch.runtimeLibraryDirs.emplace_back(bytes.begin(), bytes.end());
    }
    const LiveRunResult rr =
        vix::commands::RunCommand::detail::run_cmd_live_filtered_capture(
            runCmd,
            "",
            true,
            timeoutSec,
            useSanRuntime,
            false,
            {},
            std::move(cancelForWatch), &launch);

    int runExit = rr.exitCode;

    if (rr.failureHandled) return runExit;

    if (rr.cancelledByWatch && runExit != 130)
      return 0;

    if (rr.userInterrupted)
    {
      info(std::cerr, "Cancelled running program (SIGINT).");
      return 130;
    }

    if (runExit != 0)
    {
      std::string log = rr.stderrText;
      if (!rr.stdoutText.empty())
        log += rr.stdoutText;

      bool handled = false;
      const vix::cli::errors::RuntimeCrashEvidence evidence{
          rr.terminatedBySignal,
          rr.termSignal};

      if (vix::cli::errors::RawLogDetectors::hasAuthoritativeRuntimeEvidence(
              log,
              evidence))
      {
        const fs::path diagnosticPath =
            opt.singleCpp
                ? opt.cppFile
                : fs::path{};

        handled = vix::cli::errors::RawLogDetectors::handleRuntimeCrash(
            log,
            diagnosticPath,
            failureContext,
            evidence);

        if (!handled &&
            vix::cli::errors::RawLogDetectors::handleKnownRunFailure(log, diagnosticPath))
        {
          handled = true;
        }

        if (!handled && !rr.printed_live)
          std::cout << log << "\n";
      }

      if (!handled)
      {
        if (!rr.printed_live)
          vix::commands::RunCommand::detail::emit_captured_program_output(rr);
        std::cerr << "program exited with status " << runExit << "\n";
      }

      return runExit;
    }

    vix::commands::RunCommand::detail::emit_captured_program_output(rr);

    return 0;
  }

  static RunTarget resolve_target(const Options &opt)
  {
    RunTarget t;

    if (!opt.appName.empty())
    {
      fs::path p = opt.appName;

      std::error_code ec;

      if (fs::exists(p, ec) && !ec)
      {
        const fs::path resolvedPath =
            fs::absolute(p, ec).lexically_normal();

        if (ec)
          return t;

        if (fs::is_regular_file(resolvedPath, ec) && !ec)
        {
          const std::string ext = resolvedPath.extension().string();

          if (ext == ".cpp" || ext == ".cc" || ext == ".cxx")
          {
            t.kind = RunTargetKind::Script;
            t.path = resolvedPath;
            return t;
          }

          if (is_executable_file(resolvedPath))
          {
            t.kind = RunTargetKind::Binary;
            t.path = resolvedPath;
            return t;
          }
        }

        if (fs::is_directory(resolvedPath, ec) && !ec)
        {
          t.kind = RunTargetKind::Project;
          t.path = resolvedPath;
          return t;
        }
      }
    }

    return t;
  }

} // namespace

namespace vix::commands::RunCommand
{
  using namespace detail;

  namespace
  {
#ifndef _WIN32
    static volatile std::sig_atomic_t g_native_dev_stop_requested = 0;

    static void on_native_dev_signal(int)
    {
      g_native_dev_stop_requested = 1;
    }
#endif

    struct NativeDevInputs
    {
      std::set<fs::path> declaredFiles;
      std::set<fs::path> includedPaths;
      std::map<fs::path, std::string> documents;
      bool readable{false};
      bool operator==(const NativeDevInputs &) const = default;
    };

    [[maybe_unused]] static NativeDevInputs native_dev_inputs(
        const fs::path &projectRoot, const NativeDevInputs &previous)
    {
      namespace native = vix::engine::native;
      NativeDevInputs inputs;
      inputs.declaredFiles = {projectRoot / "vix.toml", projectRoot / "vix.lock"};
      auto documents = native::read_native_project_documents(projectRoot);
      if (!documents.value)
      {
        // Keep watching known inputs while an incomplete edit prevents parsing.
        // Their declarations never substitute for Engine/provider validation.
        inputs.declaredFiles.insert(previous.declaredFiles.begin(), previous.declaredFiles.end());
        inputs.includedPaths = previous.includedPaths;
        return inputs;
      }
      inputs.readable = documents.valid();
      if (!inputs.readable)
      {
        inputs.declaredFiles.insert(previous.declaredFiles.begin(), previous.declaredFiles.end());
        inputs.includedPaths = previous.includedPaths;
      }
      for (const auto &document : *documents.value)
      {
        const auto manifest = document.root / "vix.toml";
        inputs.documents.emplace(manifest, document.manifestIdentity);
        inputs.declaredFiles.insert(manifest);
        if (document.member != ".") inputs.includedPaths.insert(document.root);
        for (const auto &member : document.project.members)
        {
          const auto relative = native::normalize_project_relative_path(member.path);
          if (relative.empty()) continue;
          const auto logical = (document.root / relative).lexically_normal();
          std::error_code error;
          const auto physical = fs::weakly_canonical(logical, error);
          if (error) continue;
          const auto inside = physical.lexically_relative(projectRoot);
          if (inside.empty() || inside.is_absolute() || *inside.begin() == "..") continue;
          inputs.includedPaths.insert(logical);
          inputs.includedPaths.insert(physical);
          inputs.declaredFiles.insert(logical / "vix.toml");
          inputs.declaredFiles.insert(physical / "vix.toml");
        }
        const auto declare = [&](const std::string &name)
        {
          const auto relative = native::normalize_project_relative_path(name);
          if (relative.empty()) return;
          const auto input = (document.root / relative).lexically_normal();
          inputs.declaredFiles.insert(input);
          inputs.includedPaths.insert(input);
          std::error_code error;
          const auto physical = fs::weakly_canonical(input, error);
          if (error) return;
          const auto inside = physical.lexically_relative(projectRoot);
          if (inside.empty() || inside.is_absolute() || *inside.begin() == "..") return;
          // Both names matter when an authorized input is reached through an
          // alias. Engine still owns containment, type and trust validation.
          inputs.declaredFiles.insert(physical);
          inputs.includedPaths.insert(physical);
        };
        for (const auto &generator : document.project.generators)
        {
          for (const auto &input : generator.inputs) if (!input.path.empty()) declare(input.path);
          const fs::path tool{generator.executable};
          if (!tool.is_absolute() && tool.has_parent_path()) declare(generator.executable);
        }
        for (const auto &target : document.project.targets)
        {
          if (target.artifact) declare(*target.artifact);
          for (const auto &source : target.sources) declare(source);
          for (const auto &group : target.sourceGroups)
            for (const auto &source : group.sources) declare(source);
          for (const auto &header : target.configuredHeaders) declare(header.input);
          for (const auto &source : target.configuredSources) declare(source.input);
        }
      }
      return inputs;
    }

    static bool native_dev_relevant_path(const fs::path &path)
    {
      const auto name = path.filename().string();
      const auto ext = path.extension().string();
      return name == "vix.toml" || name == "vix.lock" ||
             ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".c" ||
             ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx" ||
             ext == ".ipp" || ext == ".inl";
    }

    [[maybe_unused]] static bool native_dev_batch_is_relevant(
        const vix::engine::watch::Batch &batch, const NativeDevInputs &inputs)
    {
      if (batch.overflowed)
        return true;
      for (const auto &event : batch.events)
      {
        const auto declared = [&](const fs::path &changed)
        {
          if (inputs.declaredFiles.contains(changed.lexically_normal())) return true;
          if (event.directory)
            for (const auto &input : inputs.declaredFiles)
            {
              const auto relative = input.lexically_relative(changed);
              if (!relative.empty() && !relative.is_absolute() && *relative.begin() != "..") return true;
            }
          return false;
        };
        if (declared(event.path) || (!event.oldPath.empty() && declared(event.oldPath))) return true;
        if (native_dev_relevant_path(event.path) ||
            (!event.oldPath.empty() && native_dev_relevant_path(event.oldPath)))
          return true;
      }
      return false;
    }

    static int run_native_project_dev(const Options &opt, const fs::path &projectRoot,
                                      const std::optional<std::string> &target)
    {
#ifdef _WIN32
      (void)opt;
      (void)projectRoot;
      (void)target;
      error("native vix dev process watching is not supported on this platform yet.");
      return 2;
#else
      namespace watch = vix::engine::watch;
      watch::Options watchOptions;
      watchOptions.root = projectRoot;
      watchOptions.recursive = true;
      watchOptions.debounce = std::chrono::milliseconds(60);
      watchOptions.maxBatchWindow = std::chrono::milliseconds(180);
      watchOptions.pollingInterval = std::chrono::milliseconds(100);
      watchOptions.ignoredRoots = {
          projectRoot / ".vix", projectRoot / ".git", projectRoot / ".hg",
          projectRoot / ".svn", projectRoot / "node_modules", projectRoot / ".cache"};

      std::unique_ptr<watch::FileWatcher> watcher;
      NativeDevInputs watchedInputs;
      const auto refreshInputs = [&](NativeDevInputs next)
      {
        if (watcher && next == watchedInputs) return true;
        auto options = watchOptions;
        options.includedPaths.assign(next.includedPaths.begin(), next.includedPaths.end());
        auto replacement = std::make_unique<watch::FileWatcher>(std::move(options));
        const auto started = replacement->start();
        if (!started.ok)
        { error("unable to watch native project: " + started.error); return false; }
        // The old watcher remains active until the replacement is ready.
        if (watcher) watcher->stop();
        watcher = std::move(replacement);
        watchedInputs = std::move(next);
        return true;
      };
      if (!refreshInputs(native_dev_inputs(projectRoot, watchedInputs))) return 1;

      struct SignalRestore
      {
        using Handler = void (*)(int);
        Handler oldInt{SIG_DFL};
        Handler oldTerm{SIG_DFL};
        ~SignalRestore()
        {
          std::signal(SIGINT, oldInt);
          std::signal(SIGTERM, oldTerm);
        }
      } signalRestore;
      g_native_dev_stop_requested = 0;
      signalRestore.oldInt = std::signal(SIGINT, on_native_dev_signal);
      signalRestore.oldTerm = std::signal(SIGTERM, on_native_dev_signal);

      auto waitForChange = [&]()
      {
        while (!g_native_dev_stop_requested)
        {
          const auto batch = watcher->wait_for_batch(std::chrono::milliseconds(100));
          if (batch && native_dev_batch_is_relevant(*batch, watchedInputs))
            return true;
        }
        return false;
      };

      for (;;)
      {
        if (g_native_dev_stop_requested)
          break;

        if (!refreshInputs(native_dev_inputs(projectRoot, watchedInputs))) return 1;
        vix::cli::project::native::NativeDevelopmentHooks buildHooks;
        buildHooks.showInternalTaskIdentities = false;
        if (opt.verbose)
          buildHooks.buildConfiguration = [](std::string_view description)
          { std::cerr << description; };
        vix::cli::util::OperationProgress buildProgress{"Building", std::cerr, opt.quiet, opt.verbose,
                                                        false, false};
        if (!opt.quiet && !opt.verbose)
        {
          buildHooks.planReady = [&](std::size_t total) { buildProgress.set_total(total); };
          buildHooks.transferBytes = [&](std::size_t count) { buildProgress.transferred(count); };
          buildHooks.engineEvent = [&](const vix::engine::Event &event) { buildProgress.observe(event); };
        }
        else if (!opt.quiet)
          buildHooks.engineEvent = [announced = std::set<std::string>{},
                                    guard = std::make_shared<std::mutex>()](const vix::engine::Event &event) mutable
          {
            std::lock_guard lock(*guard);
            present_native_engine_event(event, std::cerr, announced);
          };
        const auto built = vix::cli::project::native::build_native_runnable_project(
            projectRoot, target, opt.preset,
            vix::cli::project::native::AcquisitionMode::online, &buildHooks,
            opt.diagnosticMode);
        buildProgress.finish();
        if (built.cancelled)
        {
          watcher->stop();
          if (!opt.quiet) info(std::cerr, "Cancelled building native project.");
          return built.exitCode;
        }
        if (g_native_dev_stop_requested)
          break;
        auto observedInputs = native_dev_inputs(projectRoot, watchedInputs);
        if (observedInputs != watchedInputs)
        {
          if (!refreshInputs(std::move(observedInputs))) return 1;
          continue; // Rebuild with every declared input already being watched.
        }
        if (!built.success() || !built.artifactPath)
        {
          error("native dev build failed: " +
                (built.diagnostic.empty() ? "runnable artifact is unavailable" : built.diagnostic));
          if (!waitForChange())
            break;
          continue;
        }

        std::vector<fs::path> runtimeDirectories;
        for (const auto &artifact : built.artifacts)
          if (artifact.path == *built.artifactPath) runtimeDirectories = artifact.runtimeLibraryDirectories;
        bool restartRequested = false;
        const int runCode = run_executable_direct(
            *built.artifactPath, opt, "native dev program failed", opt.timeoutSec,
            opt.diagnosticMode != vix::engine::SanitizerMode::None,
            [&]()
            {
              const auto batch = watcher->wait_for_batch(std::chrono::milliseconds(100));
              if (batch && native_dev_batch_is_relevant(*batch, watchedInputs))
              {
                restartRequested = true;
                return true;
              }
              return false;
            }, runtimeDirectories);
        if (g_native_dev_stop_requested || runCode == 130)
          break;
        if (restartRequested)
          continue;
        if (runCode != 0 && !waitForChange())
          break;
        if (runCode == 0 && !waitForChange())
          break;
      }

      watcher->stop();
      return 0;
#endif
    }

    bool normalize_public_run_arguments(
        const std::vector<std::string> &args,
        std::vector<std::string> &normalized)
    {
      bool afterSeparator = false;
      bool targetSelected = false;
      bool verboseSelected = false;
      bool quietSelected = false;
      std::optional<std::string> selectedPreset;
      std::optional<vix::cli::commands::DiagnosticRequest> diagnosticRequest;
      for (std::size_t i = 0; i < args.size(); ++i)
      {
        const auto &arg = args[i];
        if (!afterSeparator && arg == "--")
        {
          afterSeparator = true;
          normalized.push_back("--");
          continue;
        }
        if (afterSeparator)
        {
          normalized.push_back(arg);
          continue;
        }
        std::string diagnosticError;
        if (vix::cli::commands::select_diagnostic_request_option(
                arg, diagnosticRequest, diagnosticError))
        {
          if (!diagnosticError.empty())
          {
            error(diagnosticError, vix::cli::diagnostics::Category::arguments);
            return false;
          }
          normalized.push_back(arg);
          continue;
        }
        if (arg == "-h" || arg == "--help" || arg == "--verbose" || arg == "--quiet" || arg == "-q")
        {
          verboseSelected = verboseSelected || arg == "--verbose";
          quietSelected = quietSelected || arg == "--quiet" || arg == "-q";
          normalized.push_back(arg);
          continue;
        }
        if (arg == "--release" || arg == "-r" || arg == "--preset" ||
            arg.rfind("--preset=", 0) == 0)
        {
          std::string preset;
          if (arg == "--release" || arg == "-r") preset = "release";
          else if (arg == "--preset")
          {
            if (i + 1 >= args.size() || args[i + 1].empty() || args[i + 1].front() == '-')
            {
              error("Missing value for --preset", vix::cli::diagnostics::Category::arguments);
              return false;
            }
            preset = args[++i];
          }
          else preset = arg.substr(9);
          if (preset.empty() || (selectedPreset && *selectedPreset != preset))
          {
            error(preset.empty() ? "Missing value for --preset" :
                  "Conflicting run preset selections", vix::cli::diagnostics::Category::arguments);
            return false;
          }
          selectedPreset = preset;
          normalized.push_back("--preset");
          normalized.push_back(std::move(preset));
          continue;
        }
        if (arg == "-d" || arg == "--dir" || arg == "--cwd" || arg == "--env" || arg == "--backend")
        {
          if (i + 1 >= args.size() || args[i + 1].empty() || args[i + 1].front() == '-')
          {
            error("Missing value for " + arg, vix::cli::diagnostics::Category::arguments);
            return false;
          }
          normalized.push_back(arg);
          const auto value = args[++i];
          if (arg == "--env" && (value.find('=') == std::string::npos || value.front() == '='))
          {
            error("--env requires KEY=VALUE with a non-empty key.", vix::cli::diagnostics::Category::arguments);
            return false;
          }
          normalized.push_back(value);
          continue;
        }
        if (arg.rfind("--dir=", 0) == 0 || arg.rfind("--cwd=", 0) == 0 || arg.rfind("--env=", 0) == 0 ||
            arg.rfind("--backend=", 0) == 0)
        {
          const auto equal = arg.find('=');
          if (equal + 1 == arg.size())
          {
            error("Missing value for " + arg.substr(0, equal), vix::cli::diagnostics::Category::arguments);
            return false;
          }
          if (arg.rfind("--env=", 0) == 0)
          {
            const auto assignment = arg.substr(6);
            if (assignment.find('=') == std::string::npos || assignment.front() == '=')
            {
              error("--env requires KEY=VALUE with a non-empty key.", vix::cli::diagnostics::Category::arguments);
              return false;
            }
          }
          normalized.push_back(arg);
          continue;
        }
        if (arg == "--cmake" || arg == "--compiler-arg" || arg == "--linker-arg" ||
            arg == "-m" || arg == "-c" || arg == "-l")
        {
          if (i + 1 >= args.size() || args[i + 1] == "--")
          {
            error("Missing value for " + arg, vix::cli::diagnostics::Category::arguments);
            return false;
          }
          normalized.push_back(arg == "-m" ? "--cmake" :
                               arg == "-c" ? "--compiler-arg" :
                               arg == "-l" ? "--linker-arg" : arg);
          normalized.push_back(args[++i]);
          continue;
        }
        if (arg.rfind("--cmake=", 0) == 0 || arg.rfind("--compiler-arg=", 0) == 0 ||
            arg.rfind("--linker-arg=", 0) == 0 || arg.rfind("-m=", 0) == 0 ||
            arg.rfind("-c=", 0) == 0 || arg.rfind("-l=", 0) == 0)
        {
          const auto equal = arg.find('=');
          if (equal + 1 == arg.size())
          {
            error("Missing value for " + arg.substr(0, equal), vix::cli::diagnostics::Category::arguments);
            return false;
          }
          if (arg.rfind("-m=", 0) == 0)
            normalized.push_back("--cmake=" + arg.substr(3));
          else if (arg.rfind("-c=", 0) == 0)
            normalized.push_back("--compiler-arg=" + arg.substr(3));
          else if (arg.rfind("-l=", 0) == 0)
            normalized.push_back("--linker-arg=" + arg.substr(3));
          else
            normalized.push_back(arg);
          continue;
        }
        if (!arg.empty() && arg.front() == '-')
        {
          vix::cli::diagnostics::Diagnostic finding;
          finding.title = "Unknown run option: " + arg;
          finding.helps.push_back("Use: vix run --help");
          vix::cli::diagnostics::present_diagnostic(
              finding, vix::cli::diagnostics::Category::arguments, std::cerr);
          return false;
        }
        if (targetSelected)
        {
          error("Run accepts one target or source file; pass program arguments after --.", vix::cli::diagnostics::Category::arguments);
          return false;
        }
        // Remote and container target forms were retired from the public CLI.
        // Keep URL-like tokens after `--` in the program-argument path above.
        if (arg.rfind("docker://", 0) == 0 ||
            arg.rfind("container://", 0) == 0 ||
            arg.rfind("ssh://", 0) == 0 ||
            arg.rfind("http://", 0) == 0 ||
            arg.rfind("https://", 0) == 0)
        {
          error("Remote and container run targets are not supported.", vix::cli::diagnostics::Category::arguments);
          return false;
        }
        const auto inputPath = fs::path{arg};
        if (inputPath.extension() == ".cc" || inputPath.extension() == ".cxx")
        {
          error("Single-source run accepts a .cpp file in format 1.", vix::cli::diagnostics::Category::arguments);
          return false;
        }
        std::error_code inputError;
        if (inputPath.extension() != ".cpp" && fs::is_regular_file(inputPath, inputError) && !inputError)
        {
          error("vix run does not accept an arbitrary binary path; select a project target or .cpp source.", vix::cli::diagnostics::Category::arguments);
          return false;
        }
        std::error_code directoryError;
        const bool isProjectDirectory = fs::is_directory(inputPath, directoryError) && !directoryError;
        if (!isProjectDirectory &&
            (inputPath.has_parent_path() || inputPath.extension() == ".exe") &&
            inputPath.extension() != ".cpp")
        {
          error("vix run accepts a project target or .cpp source, not an arbitrary binary path.", vix::cli::diagnostics::Category::arguments);
          return false;
        }
        targetSelected = true;
        normalized.push_back(arg);
      }
      if (verboseSelected && quietSelected)
      {
        error("--verbose and --quiet cannot be used together.", vix::cli::diagnostics::Category::arguments);
        return false;
      }
      return true;
    }

    int run_impl(const std::vector<std::string> &args, bool watched)
    {
      const auto grouped = vix::commands::detail::normalize_advanced_argument_groups(args);
      if (!grouped.valid())
      {
        error(grouped.error, vix::cli::diagnostics::Category::arguments);
        return 2;
      }
      std::vector<std::string> publicArgs;
      if (!normalize_public_run_arguments(grouped.arguments, publicArgs))
        return 2;
      Options opt = parse(publicArgs);
      if (watched)
        opt.watch = true;
      if (opt.parseFailed)
        return opt.parseExitCode;
    const auto resolveDiagnosticMode = [&](
        vix::cli::commands::DiagnosticProjectKind projectKind)
    {
      return vix::cli::commands::resolve_diagnostic_mode(
          watched ? vix::cli::commands::DiagnosticCommand::Dev
                  : vix::cli::commands::DiagnosticCommand::Run,
          opt.preset == "release",
          projectKind,
          opt.diagnosticRequest,
          opt.projectDiagnosticRequest);
    };

    apply_common_run_environment(opt);

    if (opt.singleCpp)
    {
      if (opt.projectSystem)
      {
        error("--backend selects a project build system and cannot be combined with a standalone source.",
              vix::cli::diagnostics::Category::arguments);
        return 2;
      }
      if (!opt.cmakeArgs.empty())
      {
        error("--cmake is available only for an external CMake project.");
        return 2;
      }
      if (!resolve_runtime_cwd(opt, fs::current_path()))
        return 2;
      opt.diagnosticMode = resolveDiagnosticMode(
          vix::cli::commands::DiagnosticProjectKind::StandaloneCpp);
      return run_script_mode(opt);
    }

    // Resolve explicit non-project inputs before considering the containing
    // CMake project.  A URI, executable, script, or container target has its
    // own public execution route and is not a CMake target name.
    const RunTarget directTarget = resolve_target(opt);
    if (opt.projectSystem && (directTarget.kind == RunTargetKind::Binary || directTarget.kind == RunTargetKind::Script))
    {
      error("--backend selects a project build system and cannot be combined with a standalone input.",
            vix::cli::diagnostics::Category::arguments);
      return 2;
    }
    switch (directTarget.kind)
    {
    case RunTargetKind::Binary:
      return run_executable_direct(
          directTarget.path,
          opt,
          "Execution failed",
          detail::effective_timeout_sec(opt));

    case RunTargetKind::Script:
      opt.singleCpp = true;
      opt.cppFile = directTarget.path;
      if (!opt.cmakeArgs.empty())
      {
        error("--cmake is available only for an external CMake project.");
        return 2;
      }
      if (!resolve_runtime_cwd(opt, fs::current_path()))
        return 2;
      opt.diagnosticMode = resolveDiagnosticMode(
          vix::cli::commands::DiagnosticProjectKind::StandaloneCpp);
      return run_script_mode(opt);

    case RunTargetKind::Unknown:
    case RunTargetKind::Project:
      break;
    }

    const fs::path cwd = fs::current_path();
    const fs::path normalizedBase = directTarget.kind == RunTargetKind::Project
        ? directTarget.path
        : (!opt.dir.empty() ? fs::absolute(fs::path(opt.dir)) : cwd);
    const auto normalizedProject =
        vix::cli::project::discover_project(normalizedBase, opt.projectSystem);
    if (!normalizedProject.success() &&
        normalizedProject.error == vix::cli::project::ProjectError::ambiguous_project_authority)
    {
      error("Project contains both vix.toml and CMakeLists.txt; project authority is ambiguous.");
      return 1;
    }
    if (!normalizedProject.success() && opt.projectSystem)
    {
      error("Requested --backend " + std::string(vix::cli::project::project_system_name(*opt.projectSystem)) +
            " is unavailable in the nearest project.");
      return 1;
    }
    if (normalizedProject.success())
    {
      if (!opt.compilerArgs.empty() || !opt.linkerArgs.empty())
      {
        error("--compiler-arg and --linker-arg are available only for a single .cpp source file.");
        return 2;
      }
      if (!opt.cmakeArgs.empty() &&
          normalizedProject.location->system != vix::cli::project::ProjectSystem::cmake)
      {
        error("--cmake is available only for an external CMake project.");
        return 2;
      }
      if (!resolve_runtime_cwd(opt, normalizedProject.location->root))
        return 2;
      const auto projectKind =
          normalizedProject.location->system == vix::cli::project::ProjectSystem::native_vix
              ? vix::cli::commands::DiagnosticProjectKind::NativeVix
              : vix::cli::commands::DiagnosticProjectKind::ExternalCMake;
      opt.diagnosticMode = resolveDiagnosticMode(projectKind);

      if (normalizedProject.location->system == vix::cli::project::ProjectSystem::cmake &&
          (opt.diagnosticRequest.kind == vix::cli::commands::DiagnosticRequestKind::Explicit ||
           opt.projectDiagnosticRequest.kind == vix::cli::commands::DiagnosticRequestKind::Explicit))
      {
        error("Vix diagnostic modes are not available for arbitrary external CMake projects.", vix::cli::diagnostics::Category::runtime, std::cerr, {"Configure sanitizer instrumentation through the project's CMake options."});
        return 2;
      }
      const std::string requestedName =
          directTarget.kind == RunTargetKind::Project ? std::string{} : opt.appName;

      if (normalizedProject.location->system == vix::cli::project::ProjectSystem::native_vix && opt.watch)
      {
        return run_native_project_dev(
            opt, normalizedProject.location->root,
            requestedName.empty() ? std::nullopt : std::optional<std::string>{requestedName});
      }

      const auto nativeRun = vix::cli::project::dispatch_native_run(
        normalizedProject,
        requestedName.empty() ? std::nullopt : std::optional<std::string>{requestedName},
          opt.runArgs, opt.preset,
        [diagnosticMode = opt.diagnosticMode, &opt,
         runtimeCwd = opt.cwd.empty() ? fs::path{} : fs::path{opt.cwd}](const vix::cli::project::ProjectLocation &location,
           const std::optional<std::string> &target, const std::vector<std::string> &arguments,
           std::string_view preset)
        {
          vix::cli::project::native::NativeDevelopmentHooks hooks;
          hooks.showInternalTaskIdentities = false;
          if (opt.verbose)
            hooks.buildConfiguration = [](std::string_view description)
            { std::cerr << description; };
          vix::cli::util::OperationProgress buildProgress{"Building", std::cerr, opt.quiet, opt.verbose,
                                                          false, false};
          hooks.launchCommand = [&opt, &buildProgress](const vix::engine::process::Command &command,
                                vix::engine::SanitizerMode mode)
          {
            buildProgress.finish();
            using namespace vix::commands::RunCommand::detail;
            RuntimeLaunch launch;
            launch.arguments = command.argv;
            const auto cwdBytes = command.workingDirectory.u8string();
            launch.cwd.assign(cwdBytes.begin(), cwdBytes.end());
            launch.environment = command.environment;
            launch.inheritEnvironment = command.inheritEnvironment;
            launch.verboseEvidence = opt.verbose;
            launch.diagnosticMode = mode;
            const auto observed = run_cmd_live_filtered_capture(
                {}, {}, true, effective_timeout_sec(opt), want_any_sanitizer(mode),
                false, {}, {}, &launch);
            emit_captured_program_output(observed);
            if (observed.userInterrupted)
              info(std::cerr, "Cancelled running program (SIGINT).");
            else if (!observed.failureHandled && observed.exitCode != 0)
              handle_runtime_exit_code(observed.exitCode, "native program", false, true);
            vix::cli::project::native::NativeDevelopmentResult result;
            result.exitCode = observed.exitCode;
            result.code = vix::cli::project::native::NativeDevelopmentErrorCode::none;
            result.runtimeProcessId = observed.directChildPid;
            result.terminatingSignal = observed.termSignal;
            result.runtimePresented = true;
            result.captureComplete = observed.evidenceComplete;
            return result;
          };
          if (!opt.quiet && !opt.verbose)
          {
            hooks.planReady = [&](std::size_t total) { buildProgress.set_total(total); };
            hooks.transferBytes = [&](std::size_t count) { buildProgress.transferred(count); };
            hooks.engineEvent = [&](const vix::engine::Event &event) { buildProgress.observe(event); };
          }
          else if (!opt.quiet)
            hooks.engineEvent = [announced = std::set<std::string>{},
                                 guard = std::make_shared<std::mutex>()](const vix::engine::Event &event) mutable
            {
              std::lock_guard lock(*guard);
              present_native_engine_event(event, std::cerr, announced);
            };
          return vix::cli::project::native::run_native_project(
              location.root, target, arguments, preset,
              vix::cli::project::native::AcquisitionMode::online, &hooks,
              diagnosticMode, runtimeCwd);
        });
      if (nativeRun)
      {
        const auto &result = *nativeRun;
        if (!result.compatibilityReason.empty() && !opt.quiet)
          info("Using CMake compatibility for " + result.compatibilityReason);
        if (result.cancelled)
        {
          if (!opt.quiet) info(std::cerr, "Cancelled building native project.");
          return result.exitCode;
        }
        if (result.runtimePresented)
        {
          if (!result.output.empty()) std::cout << result.output;
          if (!result.stderrOutput.empty()) std::cerr << result.stderrOutput;
          return result.exitCode;
        }
        bool handled = false;
        if (!result.success())
        {
          std::string runtimeLog = result.output;
          runtimeLog += result.diagnostic;
          handled = opt.diagnosticMode != vix::engine::SanitizerMode::None &&
              vix::cli::errors::RawLogDetectors::hasAuthoritativeRuntimeEvidence(runtimeLog, {}) &&
              vix::cli::errors::RawLogDetectors::handleRuntimeCrash(runtimeLog, {}, "native run", {});
          if (!handled && result.code == vix::cli::project::native::NativeDevelopmentErrorCode::build_failure &&
              (!result.output.empty() || !result.stderrOutput.empty()))
            handled = vix::cli::ErrorHandler::printBuildErrors(
                result.output + result.stderrOutput, {}, "Native run build failed");
          if (!handled)
          {
            const auto finding = vix::cli::diagnostics::from_native_failure(result, "Native run failed");
            vix::cli::diagnostics::present_diagnostic(
                finding, result.code == vix::cli::project::native::NativeDevelopmentErrorCode::build_failure
                  ? vix::cli::diagnostics::Category::build : vix::cli::diagnostics::Category::runtime, std::cerr);
          }
        }
        if (!result.output.empty() && !handled) std::cout << result.output;
        if (!result.stderrOutput.empty() && !handled) std::cerr << result.stderrOutput;
        return result.exitCode;
      }

      if (opt.watch)
      {
#ifndef _WIN32
        return run_project_watch(opt, normalizedProject.location->root);
#else
        do {
          vix::cli::diagnostics::Diagnostic finding;
          finding.severity = vix::cli::diagnostics::Severity::warning;
          finding.title = "Project watch mode is not yet implemented on Windows; running once without auto-reload.";
          vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::runtime, std::cerr);
        } while (false);
#endif
      }

      if (normalizedProject.location->system ==
          vix::cli::project::ProjectSystem::cmake)
        return run_normalized_cmake_project(
            normalizedProject.location->root, opt, requestedName);

    }

    if (!opt.cmakeArgs.empty())
    {
      error("--cmake is available only for an external CMake project.");
      return 2;
    }
    if (!opt.compilerArgs.empty() || !opt.linkerArgs.empty())
    {
      error("--compiler-arg and --linker-arg are available only for a single .cpp source file.");
      return 2;
    }

    error("No Vix or CMake project was found for this run target.", vix::cli::diagnostics::Category::runtime, std::cerr, {"Run from a project directory or pass --dir <path>."});
    return 1;
    }
  }

  int run(const std::vector<std::string> &args)
  {
    if (vix::commands::detail::has_native_emission_request(args))
      return vix::commands::BuildCommand::run(args);
    return run_impl(args, false);
  }

  int run_watched(const std::vector<std::string> &args)
  {
    return run_impl(args, true);
  }

  int help()
  {
    std::ostream &out = std::cout;
    out << "Usage:\n";
    out << "  vix run [target|source.cpp] [options] [-- program-args...]\n\n";
    out << "Build if needed, then execute a C++ program once.\n\n";
    out << "Arguments:\n";
    out << "  [target]                  Project target to run\n";
    out << "  [source.cpp]              Compile and run one source file\n";
    out << "\n";
    out << "Options:\n";
    out << "  -d, --dir <path>          Project directory\n";
    out << "      --backend <native|cmake> Select the project build authority explicitly\n";
    out << "  -r, --release             Build with release settings\n";
    out << "  --preset <name>           Select a Vix profile or project CMake configure preset\n";
    out << "  --cwd <path>              Runtime working directory\n";
    out << "  --env <K=V>               Override a runtime variable (shell variables are inherited)\n";
    out << "  --verbose                 Show additional output\n";
    out << "  -q, --quiet               Reduce command output\n";
    out << "  -h, --help                Show this help\n";
    out << "\nAdvanced:\n";
    out << "  -m, --cmake <args...>    Configure arguments for external CMake projects\n";
    out << "  -c, --compiler <args...> Compiler arguments for one source file\n";
    out << "  -l, --linker <args...>   Linker arguments for one source file\n";
    out << "  Groups end at another group or Vix option; use -c=<arg> for collisions.\n";
    out << "\nDiagnostics:\n";
    out << "  Recommended diagnostics are enabled by default in development when Vix controls compilation.\n";
    out << "  Automatic sanitizers are off on Windows; explicit modes require a GCC or Clang toolchain.\n";
    out << "  --san                     ASan + UBSan\n";
    out << "  --asan                    Detect memory-safety errors\n";
    out << "  --ubsan                   Detect undefined behavior\n";
    out << "  --tsan                    Detect data races\n";
    out << "  --diagnostics=off         Disable automatic diagnostics\n";
    out << "Examples:\n";
    out << "  vix run\n";
    out << "  vix run app -- --port 8080\n";
    out << "  vix run src/main.cpp\n";
    out << "  PORT=8080 vix src/main.cpp -- --port 8080\n";

    return 0;
  }
} // namespace vix::commands::RunCommand
