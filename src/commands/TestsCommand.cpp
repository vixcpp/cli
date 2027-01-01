#include <vix/cli/diagnostics/IssueAdapters.hpp>
/**
 *
 *  @file TestsCommand.cpp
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
#include <vix/cli/ErrorHandler.hpp>
#include <vix/cli/Style.hpp>
#include <vix/cli/util/OperationProgress.hpp>
#include <vix/cli/commands/BuildCommand.hpp>
#include <vix/cli/commands/TestsCommand.hpp>
#include <vix/cli/commands/tests/TestsDetail.hpp>
#include "../project/cmake/ExternalConfigurePreset.hpp"

#include <vix/cli/build/BuildContext.hpp>
#include <vix/cli/project/NativeProjectCommandDispatch.hpp>
#include <vix/cli/project/ProjectDiscovery.hpp>
#include <vix/cli/project/TestSelection.hpp>
#include <vix/cli/project/cmake/CMakeProjectAdapter.hpp>
#include <vix/cli/project/cmake/CTestExecution.hpp>
#include <vix/cli/project/native/NativeDevelopmentRuntime.hpp>
#include <vix/engine/ExecutionPlanning.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/Watch.hpp>

#include <vix/cli/process/Process.hpp>
#include <vix/cli/build/BuildStyle.hpp>
#include <vix/cli/errors/build/BuildErrorDetectors.hpp>
#include <vix/cli/diagnostics/Diagnostic.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>

#include <filesystem>
#include <memory>
#include <mutex>
#include <set>
#include <unordered_map>
#include <vector>
#include <string>
#include <thread>
#include <chrono>
#include <atomic>
#include <csignal>
#include <iostream>
#include <fstream>
#include <sstream>
#include <optional>
#include <cstdlib>
#include <algorithm>
#include <regex>
#include <cctype>
#include <mutex>

#include <nlohmann/json.hpp>

#include <cstdio>

#ifndef _WIN32
#include <unistd.h>
#include <fcntl.h>
#else
#include <io.h>
#include <fcntl.h>
#endif

#ifndef _WIN32
#include <sys/ioctl.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#endif

using namespace vix::cli::style;
namespace fs = std::filesystem;
namespace build = vix::cli::build;

namespace
{
  std::atomic<bool> g_stop{false};

  void on_sigint(int)
  {
    g_stop.store(true);
  }

  static int default_test_jobs()
  {
    unsigned int hc = std::thread::hardware_concurrency();

    if (hc == 0)
      return 4;

    if (hc > 64)
      hc = 64;

    return static_cast<int>(hc);
  }

  static bool is_ignored_dir(const fs::path &p)
  {
    const std::string name = p.filename().string();
    if (name.empty())
      return true;

    if (name == ".vix" || name == ".git" || name == ".idea" || name == ".vscode")
      return true;

    if (name.rfind("build", 0) == 0)
      return true;

    if (name == "dist")
      return true;

    return false;
  }

  static bool is_watched_file(const fs::path &p)
  {
    const auto ext = p.extension().string();
    return p.filename() == "vix.toml" || p.filename() == "vix.lock" || ext == ".c" ||
           ext == ".ipp" || ext == ".inl" || ext == ".cpp" || ext == ".cc" || ext == ".cxx" ||
           ext == ".hpp" || ext == ".hh" || ext == ".hxx" || ext == ".h" || ext == ".cmake" ||
           p.filename() == "CMakeLists.txt" || p.filename() == "CMakePresets.json";
  }

  static bool has_ctest_parallel_arg(const std::vector<std::string> &args)
  {
    for (std::size_t i = 0; i < args.size(); ++i)
    {
      const std::string &arg = args[i];

      if (arg == "-j" ||
          arg == "--parallel" ||
          arg == "--test-load")
      {
        return true;
      }

      if (arg.rfind("-j", 0) == 0 && arg.size() > 2)
        return true;

      if (arg.rfind("--parallel=", 0) == 0)
        return true;

      if (arg.rfind("--test-load=", 0) == 0)
        return true;
    }

    return false;
  }

  static bool has_ctest_timeout_arg(const std::vector<std::string> &args)
  {
    for (std::size_t i = 0; i < args.size(); ++i)
    {
      const std::string &arg = args[i];

      if (arg == "--timeout")
        return true;

      if (arg.rfind("--timeout=", 0) == 0)
        return true;
    }

    return false;
  }

  static bool has_native_ctest_name_filter(const std::vector<std::string> &arguments)
  {
    for (const std::string &argument : arguments)
    {
      if (argument == "-R" || argument == "--tests-regex" ||
          argument.rfind("--tests-regex=", 0) == 0)
        return true;
    }
    return false;
  }

  static std::string literal_ctest_filter(const std::string &filter)
  {
    std::string escaped;
    escaped.reserve(filter.size() + 4);
    escaped = ".*";
    for (const char character : filter)
    {
      switch (character)
      {
      case '.': case '+': case '*': case '?': case '(': case ')':
      case '[': case ']': case '{': case '}': case '^': case '$':
      case '|': case '\\':
        escaped.push_back('\\');
        break;
      default:
        break;
      }
      escaped.push_back(character);
    }
    escaped += ".*";
    return escaped;
  }

  static std::string exact_ctest_filter(const std::vector<std::string> &names)
  {
    std::string expression;
    for (const auto &name : names)
    {
      if (!expression.empty())
        expression += "|";
      expression += vix::cli::project::cmake::ctest_exact_name_regex(name);
    }
    return expression;
  }

  static int execute_ctest_observed(const std::vector<std::string> &argv)
  {
    namespace process = vix::engine::process;
    process::Command command;
    command.argv = argv;
    command.mergeStdErr = false;
    process::ObservationOptions options;
#ifndef _WIN32
    options.ownProcessGroup = true;
#endif
    // CTest owns its human-readable log. Forward it once, on its original
    // stream; retain only a bounded prefix, not a second replay copy.
    options.retainedBytes = 64 * 1024;
    options.stopRequested = &g_stop;
    options.sink.write = [](void *, process::OutputStream stream, std::string_view bytes) noexcept {
      FILE *sink = stream == process::OutputStream::stdout_stream ? stdout : stderr;
      return std::fwrite(bytes.data(), 1, bytes.size(), sink) == bytes.size() &&
        std::fflush(sink) == 0;
    };
    const auto result = process::observe(command, options);
    if (result.interrupted || g_stop.load())
      return 130;
    const bool captureFailed = !result.captureComplete || result.sinkClosed;
    if (!result.started || result.exitCode != 0 || captureFailed)
    {
      namespace d = vix::cli::diagnostics;
      d::Diagnostic diagnostic;
      diagnostic.identity = "runtime.unrecognized";
      diagnostic.domainCode = "ctest.process";
      diagnostic.origin = "CTest";
      diagnostic.title = !result.started ? "unable to start CTest" :
        captureFailed ? "CTest output capture is incomplete" :
        "external tests exited with status " + std::to_string(result.exitCode);
      if (!result.errorMessage.empty()) diagnostic.notes.push_back(result.errorMessage);
      if (result.terminatingSignal != 0)
        diagnostic.notes.push_back("terminated by signal " + std::to_string(result.terminatingSignal));
      d::present_diagnostic(diagnostic, d::Category::runtime, std::cerr);
      return result.exitCode == 0 ? 1 : result.exitCode;
    }
    return 0;
  }

  static int run_normalized_cmake_tests(
      const vix::commands::TestsCommand::detail::Options &opt)
  {
    const auto location = vix::cli::project::discover_project(opt.projectDir, opt.projectSystem);
    if (!location.success() ||
        location.location->system != vix::cli::project::ProjectSystem::cmake)
      return -1;

    const std::string &presetName = opt.preset;
    const auto projectPreset = vix::cli::project::cmake::resolve_external_configure_preset(
        location.location->root, presetName, "Ninja",
        presetName == "release" ? "Release" : "Debug");
    if (!projectPreset.error.empty())
    {
      error(projectPreset.error);
      return 2;
    }
    const std::string configuration = presetName == "release" ? "Release" :
        projectPreset.preset ? projectPreset.preset->buildType : "Debug";
    std::vector<std::string> buildArgs{
        "--dir", location.location->root.string(),
        "--preset", presetName,
        "--require-project-metadata",
        "--quiet"};
    if (opt.projectSystem)
      buildArgs.push_back("--backend=" + std::string(vix::cli::project::project_system_name(*opt.projectSystem)));
    // A project preset owns whether tests are configured. Keep legacy Vix
    // behavior for projects without a matching configure preset.
    if (!projectPreset.preset)
      buildArgs.push_back("--cmake=-DBUILD_TESTING=ON");
    std::filesystem::path backendDirectory;
    const int buildCode = vix::commands::BuildCommand::run_internal(
        buildArgs, &backendDirectory, &g_stop);
    if (buildCode != 0)
      return buildCode;

    if (backendDirectory.empty())
    {
      error("External CMake test build did not report its Vix-owned backend directory.");
      return 1;
    }

    if (opt.ctestMode)
    {
      const auto argv = vix::cli::project::cmake::ctest_execution_argv(
          backendDirectory, configuration, std::nullopt, opt.ctestArgs);
      return execute_ctest_observed(argv);
    }

    const vix::cli::project::cmake::SnapshotRequest request{
        backendDirectory, configuration};
    const auto snapshot = vix::cli::project::cmake::load_cmake_project_snapshot(
        *location.location, request);
    if (!snapshot.success())
    {
      error("Unable to discover configured tests (" +
            std::string(vix::cli::project::to_string(*snapshot.error)) + ").");
      return 1;
    }

    std::optional<vix::cli::project::Test> selected;
    if (opt.exactTestName)
    {
      const auto selection = vix::cli::project::select_test_by_name(
          *snapshot.snapshot, *opt.exactTestName);
      if (!selection.success())
      {
        error("Unable to resolve test '" + *opt.exactTestName + "' (" +
              std::string(vix::cli::project::to_string(*selection.error)) + ").");
        return 1;
      }
      selected = *selection.test;
    }

    if (snapshot.snapshot->project.tests.empty())
    {
      info("No tests registered.");
      return 0;
    }

    std::vector<std::string> matchingNames;
    if (!opt.testPattern.empty())
    {
      for (const auto &test : snapshot.snapshot->project.tests)
        if (test.name.find(opt.testPattern) != std::string::npos)
          matchingNames.push_back(test.name);
      if (matchingNames.empty())
      {
        info("No tests matched filter '" + opt.testPattern + "'.");
        return 0;
      }
    }

    if (opt.list)
    {
      for (const auto &test : snapshot.snapshot->project.tests)
        if ((!selected || test.id == selected->id) &&
            (opt.testPattern.empty() || test.name.find(opt.testPattern) != std::string::npos))
          std::cout << test.name << "\n";
      return 0;
    }

    if (selected &&
        (!opt.testPattern.empty() || has_native_ctest_name_filter(opt.ctestArgs)))
    {
      error("--exact-test cannot be combined with a native CTest name filter.");
      return 2;
    }

    const std::optional<std::string> exactName =
        selected ? std::optional<std::string>{selected->name} : std::nullopt;
    std::vector<std::string> nativeArguments = opt.ctestArgs;
    if (!matchingNames.empty())
    {
      nativeArguments.push_back("-R");
      nativeArguments.push_back(exact_ctest_filter(matchingNames));
    }
    if (opt.list)
      nativeArguments.push_back("-N");
    if (!has_ctest_parallel_arg(nativeArguments))
    {
      nativeArguments.push_back("--parallel");
      nativeArguments.push_back(std::to_string(default_test_jobs()));
    }
    if (!has_ctest_timeout_arg(nativeArguments))
    {
      nativeArguments.push_back("--timeout");
      nativeArguments.push_back("60");
    }
    const auto argv = vix::cli::project::cmake::ctest_execution_argv(
        request.buildRoot, request.configuration, exactName, nativeArguments);
    return execute_ctest_observed(argv);
  }

  static int run_tests_once(vix::commands::TestsCommand::detail::Options opt)
  {
    const auto discovered = vix::cli::project::discover_project(opt.projectDir, opt.projectSystem);
    if (!discovered.success() &&
        discovered.error == vix::cli::project::ProjectError::ambiguous_project_authority)
    {
      error("Project contains both vix.toml and CMakeLists.txt; project authority is ambiguous.");
      return 1;
    }
    if (!discovered.success() && opt.projectSystem)
    {
      error("Requested --backend " + std::string(vix::cli::project::project_system_name(*opt.projectSystem)) +
            " is unavailable in the nearest project.");
      return 1;
    }
    const auto projectKind = discovered.success()
        ? (discovered.location->system == vix::cli::project::ProjectSystem::native_vix
               ? vix::cli::commands::DiagnosticProjectKind::NativeVix
               : vix::cli::commands::DiagnosticProjectKind::ExternalCMake)
        : vix::cli::commands::DiagnosticProjectKind::Unknown;
    if ((opt.targetTriple || !opt.sysroot.empty()) &&
        projectKind != vix::cli::commands::DiagnosticProjectKind::NativeVix)
    {
      error("Native test platform and sysroot selection require vix.toml; external CMake retains its toolchain and runner authority.",
          vix::cli::diagnostics::Category::toolchain);
      return 2;
    }
    opt.diagnosticMode = vix::cli::commands::resolve_diagnostic_mode(
        vix::cli::commands::DiagnosticCommand::Test,
        opt.preset == "release",
        projectKind,
        opt.diagnosticRequest);
    if (opt.targetTriple && !opt.targetTriple->empty() &&
        opt.diagnosticRequest.kind == vix::cli::commands::DiagnosticRequestKind::Unspecified)
      opt.diagnosticMode = vix::engine::SanitizerMode::None; // No implicit instrumentation of a target runner.
    if (discovered.success() &&
        discovered.location->system == vix::cli::project::ProjectSystem::cmake &&
        opt.diagnosticRequest.kind == vix::cli::commands::DiagnosticRequestKind::Explicit)
    {
      error("Vix diagnostic modes are not available for arbitrary external CMake projects.", vix::cli::diagnostics::Category::runtime, std::cerr, {"Configure sanitizer instrumentation through the project's CMake options."});
      return 2;
    }
    if (opt.ctestMode &&
        (!discovered.success() ||
         discovered.location->system != vix::cli::project::ProjectSystem::cmake))
    {
      error("--ctest is available only for external CMake projects.");
      return 2;
    }
    const auto nativeTests = vix::cli::project::dispatch_native_tests(
      discovered, opt.exactTestName, opt.list, opt.ctestArgs, opt.testPattern,
      opt.preset,
      [diagnosticMode = opt.diagnosticMode, quiet = opt.quiet, failFast = opt.failFast, verbose = opt.verbose,
       targetTriple = opt.targetTriple.value_or(""), sysroot = opt.sysroot](const vix::cli::project::ProjectLocation &location,
         const std::optional<std::string> &testName, bool listOnly,
         const std::vector<std::string> &ctestArguments, std::string_view testPattern,
         std::string_view preset)
      {
        const std::string literalFilter = testPattern.empty()
            ? std::string{}
            : literal_ctest_filter(std::string(testPattern));
        vix::cli::project::native::NativeDevelopmentHooks hooks;
        hooks.showInternalTaskIdentities = false;
        if (verbose)
          hooks.buildConfiguration = [](std::string_view description)
          { std::cerr << description; };
        hooks.stopRequested = &g_stop;
        vix::cli::util::OperationProgress buildProgress{"Building tests", std::cerr, quiet, verbose};
        if (!quiet && !verbose)
        {
          hooks.planReady = [&](std::size_t total) { buildProgress.set_total(total); };
          hooks.testPlanReady = [&](std::size_t total) { buildProgress.set_phase("Testing", total, "tests"); };
          hooks.transferBytes = [&](std::size_t count) { buildProgress.transferred(count); };
          hooks.engineEvent = [&](const vix::engine::Event &event) { buildProgress.observe(event); };
        }
        else if (!quiet) hooks.engineEvent = [announced = std::set<std::string>{},
                                             guard = std::make_shared<std::mutex>()](const vix::engine::Event &event) mutable
        {
          std::lock_guard lock(*guard);
          if (event.kind != vix::engine::EventKind::TaskStarted) return;
          if (event.taskId.starts_with("compile:"))
          {
            const auto end = event.taskId.find(':', 8);
            const auto label = "Compiling " + event.taskId.substr(8,
                end == std::string::npos ? std::string::npos : end - 8);
            if (announced.insert(label).second) vix::cli::style::info(std::cerr, label);
          }
          else if (event.taskId.starts_with("link:"))
          {
            const auto label = "Linking " + event.taskId.substr(5);
            if (announced.insert(label).second) vix::cli::style::info(std::cerr, label);
          }
        };
        return vix::cli::project::native::test_native_project(
            location.root, testName, listOnly, ctestArguments, literalFilter, preset,
            vix::cli::project::native::AcquisitionMode::online, &hooks, diagnosticMode,
            failFast, default_test_jobs(), targetTriple, sysroot);
      });
    if (nativeTests)
    {
      const auto &result = *nativeTests;
      if (!result.compatibilityReason.empty() && !opt.quiet)
        info("Using CMake compatibility for " + result.compatibilityReason);
      if (result.cancelled || g_stop.load())
      {
        g_stop.store(true);
        if (!opt.quiet) info(std::cerr, "Cancelled testing.");
        return 130;
      }
      if (!result.success() &&
          result.code == vix::cli::project::native::NativeDevelopmentErrorCode::build_failure)
      {
        if (result.output.empty() && result.stderrOutput.empty())
        {
          const auto finding = vix::cli::diagnostics::from_native_failure(result, "Native test build failed");
          vix::cli::diagnostics::present_diagnostic(finding,
              vix::cli::diagnostics::Category::build, std::cerr);
        }
        else
          vix::cli::ErrorHandler::printBuildErrors(result.output + result.stderrOutput, {},
                                                   "Native test build failed", opt.verbose);
        return 2;
      }
      if (!opt.quiet)
        for (const auto &name : result.platformExcludedTests)
          info("Not run on this host: " + name);
      if (result.testObservations.empty() && !result.platformExcludedTests.empty() && result.exitCode == 77)
      {
        if (!opt.quiet) info("Finished 0 passed, 0 failed, " + std::to_string(result.platformExcludedTests.size()) + " not run");
        return 77;
      }
      if (!result.testObservations.empty())
      {
        if (!opt.quiet) info("Testing " + result.testProjectName);
        std::size_t passed = 0;
        std::size_t failed = 0;
        std::size_t skipped = 0;
        for (const auto &test : result.testObservations)
        {
          const bool complete = test.started && test.evidenceComplete &&
                                test.captureComplete && test.errorMessage.empty();
          const bool wasSkipped = complete && !test.timedOut && test.terminatingSignal == 0 && test.skipped;
          const bool succeeded = !wasSkipped && complete && !test.timedOut && test.terminatingSignal == 0 &&
              (test.compileCheck ? test.acceptedCompileCheck : test.exitCode == test.expectedExitCode);
          if (wasSkipped) ++skipped; else if (succeeded) ++passed; else ++failed;
          if (!opt.quiet)
          {
            std::cout << "    " << test.name << " ... "
                      << (wasSkipped ? "skipped" : succeeded ? "ok" : "FAILED");
            if (wasSkipped) std::cout << " (exit " << test.exitCode << ")";
            if (succeeded && test.compileCheck)
              std::cout << (test.compileCheckKind == vix::engine::native::NativeTestKind::compile_pass
                  ? " (expected compiler acceptance)" : " (expected compiler rejection)");
            else if (succeeded && test.expectedExitCode != 0)
              std::cout << " (expected exit " << test.exitCode << ")";
            if (!succeeded && !wasSkipped)
            {
              if (test.timedOut)
                std::cout << " (time limit exceeded; incomplete process evidence)";
              else if (test.terminatingSignal != 0)
                std::cout << " (signal " << test.terminatingSignal << ")";
              else if (complete)
              {
                std::cout << " (exit " << test.exitCode;
                if (test.expectedExitCode != 0) std::cout << ", expected " << test.expectedExitCode;
                std::cout << ")";
              }
              else
                std::cout << " (incomplete process evidence)";
            }
            std::cout << '\n';
          }
          if (!succeeded || opt.verbose)
          {
            if (!test.stdoutEvidence.empty())
              std::cout.write(test.stdoutEvidence.data(),
                              static_cast<std::streamsize>(test.stdoutEvidence.size()));
            if (!test.stderrEvidence.empty())
              std::cerr.write(test.stderrEvidence.data(),
                              static_cast<std::streamsize>(test.stderrEvidence.size()));
            if (!test.errorMessage.empty())
              std::cerr << test.errorMessage << '\n';
            if (!test.compileCheckFailure.empty())
              std::cerr << test.compileCheckFailure << '\n';
          }
        }
        if (!opt.quiet)
          info("Finished " + std::to_string(passed) + " passed, " +
               std::to_string(failed) + " failed" + (skipped ? ", " + std::to_string(skipped) + " skipped" : "") +
               (result.platformExcludedTests.empty() ? "" : ", " + std::to_string(result.platformExcludedTests.size()) + " not run"));
        std::cout.flush();
        std::cerr.flush();
        if (result.exitCode == 0 || result.exitCode == 1 || (result.exitCode == 77 && skipped == result.testObservations.size()))
          return result.exitCode;
      }
      if (!result.output.empty()) std::cout << result.output;
      if (!result.success())
      {
        if (result.code == vix::cli::project::native::NativeDevelopmentErrorCode::process_execution_failure)
        {
          vix::cli::diagnostics::Diagnostic finding;
          finding.identity = "runtime.unrecognized";
          const bool executing = !result.testProjectName.empty();
          finding.origin = executing ? "native test executable" :
                                     "native project orchestration";
          const std::string_view operation = executing ? "native test execution" :
                                                         "native test operation";
          finding.basis = vix::cli::diagnostics::ClaimBasis::observed;
          finding.title = std::string{operation} + " failed with status " +
              std::to_string(result.exitCode);
          if (!result.diagnostic.empty())
            finding.notes.push_back(result.diagnostic);
          vix::cli::diagnostics::present_diagnostic(
              finding, vix::cli::diagnostics::Category::runtime, std::cerr);
        }
        else
          { const auto finding = vix::cli::diagnostics::from_native_failure(result, "Native tests failed");
            vix::cli::diagnostics::present_diagnostic(finding,
              result.code == vix::cli::project::native::NativeDevelopmentErrorCode::build_failure
                ? vix::cli::diagnostics::Category::build : vix::cli::diagnostics::Category::runtime, std::cerr); }
      }
      return result.exitCode;
    }
    const int normalized = run_normalized_cmake_tests(opt);
    if (normalized != -1)
      return normalized;

    error("No native vix.toml or external CMake project was discovered.");
    return 1;
  }
} // namespace

namespace vix::commands::TestsCommand
{
  int run(const std::vector<std::string> &args)
  {
    const auto opt = vix::commands::TestsCommand::detail::parse(args);
    if (opt.parseFailed)
    {
      vix::cli::diagnostics::Diagnostic finding;
      finding.title = opt.parseError;
      finding.helps.push_back("Use: vix test --help");
      vix::cli::diagnostics::present_diagnostic(
          finding, vix::cli::diagnostics::Category::arguments, std::cerr);
      return 2;
    }
    g_stop.store(false);
    struct SignalRestore
    {
      using Handler = void (*)(int);
      Handler previous;
      ~SignalRestore()
      {
        std::signal(SIGINT, previous);
      }
    } restore{std::signal(SIGINT, on_sigint)};

    if (!opt.watch)
    {
      const int code = run_tests_once(opt);

      return code;
    }

    if (!opt.quiet)
      info("Watching test inputs. Press Ctrl+C to stop.");

    const auto location = vix::cli::project::discover_project(opt.projectDir, opt.projectSystem);
    const fs::path projectDir =
        location.success() ? location.location->root : fs::absolute(opt.projectDir);

    namespace watch = vix::engine::watch;
    watch::Options watchOptions;
    watchOptions.root = projectDir;
    watchOptions.ignoredRoots = {projectDir / ".vix", projectDir / ".git", projectDir / "build",
                                 projectDir / "dist"};
    watch::FileWatcher watcher(watchOptions);
    const auto started = watcher.start();
    if (!started.ok)
    {
      error("Unable to watch test inputs: " + started.error);
      return 1;
    }
    int lastCode = run_tests_once(opt);
    while (!g_stop.load())
    {
      const auto batch = watcher.wait_for_batch(std::chrono::milliseconds(250));
      if (!batch)
        continue;
      bool changed = batch->overflowed;
      auto relevant = [&](const fs::path &path)
      {
        if (!is_watched_file(path))
          return false;
        for (auto parent = path.parent_path(); !parent.empty() && parent != projectDir;
             parent = parent.parent_path())
        {
          if (is_ignored_dir(parent))
            return false;
          if (parent == parent.parent_path())
            break;
        }
        return true;
      };
      for (const auto &event : batch->events)
        changed = changed || relevant(event.path) || relevant(event.oldPath);
      if (!changed || g_stop.load())
        continue;
      if (!opt.quiet)
        section_title(std::cout, "Re-running tests");
      lastCode = run_tests_once(opt);
    }
    watcher.stop();

    std::cout << "\n";
    if (!opt.quiet)
      success("Stopped test watch mode.");
    return lastCode;
  }

  int help()
  {
    std::ostream &out = std::cout;

    out << "Usage:\n";
    out << "  vix test [filter] [options]\n\n";
    out << "Run project tests, optionally matching a test-name filter.\n\n";
    out << "Arguments:\n";
    out << "  [filter]                  Literal, case-sensitive test-name substring\n\n";
    out << "Options:\n";
    out << "  -d, --dir <path>          Project root\n";
    out << "      --backend <native|cmake> Select the project build authority explicitly\n";
    out << "  -r, --release             Use the Release configuration\n";
    out << "  --preset <name>           Select a Vix profile or project CMake configure preset\n";
    out << "  -p, --platform <triple>   Native test target platform; run tests require a host runner\n";
    out << "      --sysroot <path>      Native target SDK root, relative to the invocation directory\n";
    out << "  --list                    List tests without running them\n";
    out << "  -w, --watch               Run tests again when project files change\n";
    out << "  --fail-fast               Stop after the first failure\n";
    out << "  --verbose                 Show additional output\n";
    out << "  -q, --quiet               Reduce command output\n";
    out << "\nDiagnostics:\n";
    out << "  Recommended diagnostics are enabled by default for native development tests.\n";
    out << "  Automatic sanitizers are off on Windows; explicit modes require a GCC or Clang toolchain.\n";
    out << "  --san                     ASan + UBSan\n";
    out << "  --asan                    Detect memory-safety errors\n";
    out << "  --ubsan                   Detect undefined behavior\n";
    out << "  --tsan                    Detect data races\n";
    out << "  --diagnostics=off         Disable automatic diagnostics\n";
    out << "\nAdvanced:\n";
    out << "  --ctest <args...>         Forward remaining arguments to CTest (external CMake only)\n";
    out << "  -h, --help                Show this help\n\n";
    out << "Examples:\n";
    out << "  vix test\n";
    out << "  vix test --list\n";
    out << "  vix test network -d examples/project\n";
    out << "  vix test --ctest -L integration\n";

    return 0;
  }
} // namespace vix::commands::TestsCommand
