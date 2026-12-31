/**
 *
 *  @file RunScript.cpp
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
#include <vix/cli/Style.hpp>
#include <vix/cli/build/BuildStyle.hpp>
#include <vix/cli/commands/InstallCommand.hpp>
#include <vix/cli/build/CompilationPolicy.hpp>
#include <vix/cli/commands/helpers/TextHelpers.hpp>
#include <vix/cli/commands/run/RunDetail.hpp>
#include <vix/cli/commands/run/RunScriptHelpers.hpp>
#include <vix/cli/commands/run/detail/DirectScriptRunner.hpp>
#include <vix/cli/commands/run/detail/RunnableExecutableResolver.hpp>
#include <vix/cli/commands/run/detail/ScriptCMake.hpp>
#include <vix/cli/commands/run/detail/ScriptProbe.hpp>
#include <vix/cli/errors/RawLogDetectors.hpp>
#include <vix/cli/util/Ui.hpp>
#include <vix/cli/util/Fs.hpp>
#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/Process.hpp>
#include <vix/env/Legacy.hpp>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#include <vix/cli/commands/run/detail/ChildSetup.hpp>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

using namespace vix::cli::style;

namespace vix::commands::RunCommand::detail
{
  namespace fs = std::filesystem;
  namespace text = vix::cli::commands::helpers;

  namespace
  {
#ifndef _WIN32
    bool present_setup_failure(ChildSetupPipe &pipe)
    {
      SetupFailure failure;
      const int status = pipe.receive(failure);
      if (status == 0) return false;
      vix::cli::diagnostics::Diagnostic finding;
      finding.origin = "POSIX child setup";
      finding.domainCode = "child.pre_exec";
      finding.title = status < 0 ? "Child setup evidence capture failed" : "Unable to start child process";
      if (status > 0)
      {
        const char *stage = [&]
        {
          switch (failure.stage)
          {
            case SetupStage::gate: return "restart gate";
            case SetupStage::stdout_redirect: return "stdout redirection";
            case SetupStage::stderr_redirect: return "stderr redirection";
            case SetupStage::directory: return "working directory";
            case SetupStage::environment: return "child environment";
            case SetupStage::execute: return "exec";
          }
          return "unknown setup stage";
        }();
        finding.notes = {stage, "errno=" + std::to_string(failure.error) + ": " + std::strerror(failure.error)};
      }
      vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::runtime, std::cerr);
      return true;
    }

    volatile sig_atomic_t g_single_cpp_watch_interrupted = 0;

    void on_single_cpp_watch_signal(int)
    {
      g_single_cpp_watch_interrupted = 1;
    }

    struct SingleCppWatchSignalGuard
    {
      struct sigaction previous {};
      bool installed = false;

      SingleCppWatchSignalGuard()
      {
        g_single_cpp_watch_interrupted = 0;
        struct sigaction action {};
        action.sa_handler = on_single_cpp_watch_signal;
        sigemptyset(&action.sa_mask);
        action.sa_flags = 0;
        installed = ::sigaction(SIGINT, &action, &previous) == 0;
      }

      ~SingleCppWatchSignalGuard()
      {
        if (installed)
          ::sigaction(SIGINT, &previous, nullptr);
      }
    };

    // Single-file builds do not produce BuildEvent values: direct compilation
    // and the generated CMake fallback both capture their compiler output.
    // Keep their presentation local to this watch loop so the project dev
    // session continues to own its existing renderer.
    class SingleFileBuildPresentation
    {
    public:
      explicit SingleFileBuildPresentation(const fs::path &script)
          : file_(script.filename().string()),
            interactive_(::isatty(STDOUT_FILENO) != 0)
      {
      }

      void start()
      {
        if (!interactive_)
          return;

        active_.store(true, std::memory_order_release);
        worker_ = std::thread([this]()
        {
          // A quick rebuild needs no transient UI.  This is deliberately a
          // generic presentation delay, not a source- or runtime-specific
          // threshold.
          std::unique_lock<std::mutex> lock(waitMutex_);
          if (wake_.wait_for(lock, std::chrono::milliseconds(250), [this]()
                             { return !active_.load(std::memory_order_acquire); }))
            return;
          lock.unlock();
          if (!active_.load(std::memory_order_acquire))
            return;

          shown_.store(true, std::memory_order_release);
          std::size_t frame = 0;
          while (active_.load(std::memory_order_acquire))
          {
            constexpr std::size_t width = 18;
            const std::size_t filled = (frame % width) + 1;
            std::cout << "\r\033[2KRebuilding " << file_
                      << "  build ["
                      << std::string(filled, '=')
                      << ">"
                      << std::string(width - filled, ' ')
                      << "]" << std::flush;
            ++frame;
            std::this_thread::sleep_for(std::chrono::milliseconds(90));
          }
        });
      }

      void finish()
      {
        active_.store(false, std::memory_order_release);
        wake_.notify_one();
        if (worker_.joinable())
          worker_.join();

        if (shown_.exchange(false, std::memory_order_acq_rel))
          std::cout << "\r\033[2K" << std::flush;
      }

      ~SingleFileBuildPresentation()
      {
        finish();
      }

    private:
      std::string file_;
      bool interactive_ = false;
      std::atomic<bool> active_{false};
      std::atomic<bool> shown_{false};
      std::mutex waitMutex_;
      std::condition_variable wake_;
      std::thread worker_;
    };

#endif

    bool ensure_script_exists(const fs::path &script);
    std::vector<std::string> extract_script_include_prefixes_for_autodeps(const fs::path &cppPath);
    bool script_may_use_dep_id(const std::vector<std::string> &includePrefixes,
                               const std::string &depId);
    void apply_auto_deps_includes_from_deps_folder(Options &opt, const fs::path &startDir);

    struct ScriptProjectState
    {
      fs::path script;
      std::string exeName;
      std::string targetName;
      fs::path scriptsRoot;
      fs::path projectDir;
      fs::path cmakeLists;
      fs::path buildDir;
      fs::path exePath;
      fs::path sigFile;
      fs::path graphFingerprintFile;
      fs::path configureLogPath;
      fs::path buildLogPath;
      std::vector<fs::path> dependencyRoots;

      bool useVixRuntime = false;
      bool needConfigure = true;
      bool skipBuild = false;

      std::string configSignature;
    };

    ScriptProjectState make_state_from_cmake_plan(const CMakeScriptPlan &plan)
    {
      ScriptProjectState state;
      state.script = plan.scriptPath;
      state.exeName = plan.exeName;
      state.targetName = plan.targetName;
      state.scriptsRoot = plan.scriptsRoot;
      state.projectDir = plan.projectDir;
      state.cmakeLists = plan.cmakeListsPath;
      state.buildDir = plan.buildDir;
      state.exePath = plan.exePath;
      state.sigFile = plan.signatureFile;
      state.graphFingerprintFile = plan.projectDir / ".vix-build.graph";
      state.configureLogPath = plan.configureLogPath;
      state.buildLogPath = plan.buildLogPath;
      state.dependencyRoots = plan.dependencyRoots;
      state.useVixRuntime = plan.useVixRuntime;
      state.needConfigure = plan.shouldConfigure;
      state.skipBuild = !plan.shouldBuild;
      state.configSignature = plan.configSignature;
      return state;
    }

    std::string cmake_graph_path_fingerprint(const fs::path &path)
    {
      std::error_code ec;
      const fs::path absolute = fs::absolute(path, ec).lexically_normal();
      if (ec || !fs::is_regular_file(absolute, ec) || ec)
        return {};

      const auto size = fs::file_size(absolute, ec);
      if (ec)
        return {};
      const auto mtime = fs::last_write_time(absolute, ec);
      if (ec)
        return {};
      return absolute.string() + "|" + std::to_string(size) + "|" +
             vix::cli::util::file_time_ticks_decimal(mtime);
    }

    std::string cmake_graph_content_fingerprint(const fs::path &path)
    {
      const std::string identity = cmake_graph_path_fingerprint(path);
      if (identity.empty())
        return {};
      return identity + "|content=" +
             std::to_string(std::hash<std::string>{}(text::read_text_file_or_empty(path)));
    }

    void append_cmake_depfile_inputs(
        const fs::path &depfile,
        std::vector<std::string> &inputs)
    {
      std::string depContents = text::read_text_file_or_empty(depfile);
      for (std::size_t pos = 0; (pos = depContents.find("\\\\\n", pos)) != std::string::npos;)
        depContents.replace(pos, 2, " ");
      const auto colon = depContents.find(':');
      if (colon == std::string::npos)
        return;
      std::istringstream stream(depContents.substr(colon + 1));
      std::string token;
      while (stream >> token)
      {
        if (const std::string fp = cmake_graph_path_fingerprint(token); !fp.empty())
          inputs.push_back(std::move(fp));
      }
    }

    void append_cmake_depfile_paths(
        const fs::path &depfile,
        std::vector<fs::path> &paths)
    {
      std::string contents = text::read_text_file_or_empty(depfile);
      for (std::size_t pos = 0; (pos = contents.find("\\\\\n", pos)) != std::string::npos;)
        contents.replace(pos, 2, " ");
      const auto colon = contents.find(':');
      if (colon == std::string::npos)
        return;
      std::istringstream stream(contents.substr(colon + 1));
      std::string token;
      while (stream >> token)
        paths.emplace_back(token);
    }

    std::vector<fs::path> cmake_script_watch_inputs(const ScriptProjectState &state)
    {
      std::vector<fs::path> paths = {state.script, state.cmakeLists};
      std::error_code ec;
      const fs::path cmakeFiles = state.buildDir / "CMakeFiles";
      if (fs::exists(cmakeFiles, ec) && !ec)
      {
        for (fs::recursive_directory_iterator it(cmakeFiles, ec), end;
             !ec && it != end;
             it.increment(ec))
        {
          if (it->is_regular_file(ec) && it->path().extension() == ".d")
            append_cmake_depfile_paths(it->path(), paths);
        }
      }
      return paths;
    }

    std::string make_cmake_graph_fingerprint(const ScriptProjectState &state)
    {
      std::vector<std::string> inputs;
      inputs.reserve(256);
      for (const fs::path &path : {state.script, state.cmakeLists, state.buildDir / "build.ninja", state.buildDir / "CMakeCache.txt"})
      {
        if (const std::string fp = cmake_graph_path_fingerprint(path); !fp.empty())
          inputs.push_back(std::move(fp));
      }

      std::error_code ec;
      const fs::path cmakeFiles = state.buildDir / "CMakeFiles";
      if (fs::exists(cmakeFiles, ec) && !ec)
      {
        for (fs::recursive_directory_iterator it(cmakeFiles, ec), end; !ec && it != end; it.increment(ec))
        {
          if (!it->is_regular_file(ec) || it->path().extension() != ".d")
            continue;
          append_cmake_depfile_inputs(it->path(), inputs);
        }
      }

      // Dependency roots originate from manifest/registry metadata collected by
      // ScriptProbe. Restrict the scan to build inputs, never the caller's
      // whole repository.
      std::vector<fs::path> dependencyRoots = state.dependencyRoots;
      dependencyRoots.push_back(state.script.parent_path() / ".vix" / "deps");
      for (const auto &root : dependencyRoots)
      {
        if (!fs::exists(root, ec) || ec)
        {
          ec.clear();
          continue;
        }
        for (fs::recursive_directory_iterator it(
                 root,
                 fs::directory_options::skip_permission_denied |
                     fs::directory_options::follow_directory_symlink,
                 ec),
             end;
             !ec && it != end;
             it.increment(ec))
        {
          if (it->is_directory(ec) && it->path().filename() == ".git")
          {
            it.disable_recursion_pending();
            continue;
          }
          if (!it->is_regular_file(ec))
            continue;
          const std::string name = it->path().filename().string();
          const std::string ext = it->path().extension().string();
          if (name == "CMakeLists.txt" || name == "vix.lock" || name == "vix_deps.cmake" ||
              ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".c" ||
              ext == ".h" || ext == ".hpp" || ext == ".hh" || ext == ".hxx" || ext == ".ipp")
          {
            if (const std::string fp = cmake_graph_content_fingerprint(it->path()); !fp.empty())
              inputs.push_back(std::move(fp));
          }
        }
        ec.clear();
      }

      // Imported libraries are explicit order-only inputs of Ninja link edges.
      // Fingerprint these artifacts without asking Ninja to re-evaluate the graph.
      const std::string ninja = text::read_text_file_or_empty(state.buildDir / "build.ninja");
      std::istringstream ninjaLines(ninja);
      std::string line;
      while (std::getline(ninjaLines, line))
      {
        const auto pipe = line.find(" | ");
        if (pipe == std::string::npos)
          continue;
        std::istringstream paths(line.substr(pipe + 3));
        std::string path;
        while (paths >> path)
        {
          if (const std::string fp = cmake_graph_path_fingerprint(path); !fp.empty())
            inputs.push_back(std::move(fp));
        }
      }

      // A CONFIG package can change usage requirements without changing the
      // application source. CMakeCache records the resolved package directories.
      std::istringstream cacheLines(text::read_text_file_or_empty(state.buildDir / "CMakeCache.txt"));
      while (std::getline(cacheLines, line))
      {
        const auto marker = line.find(":PATH=");
        if (marker == std::string::npos || line.rfind("_DIR", marker) != marker - 4)
          continue;
        const fs::path packageDir = line.substr(marker + 6);
        for (fs::directory_iterator it(packageDir, ec), end; !ec && it != end; it.increment(ec))
        {
          if (it->is_regular_file(ec) && it->path().extension() == ".cmake")
          {
            if (const std::string fp = cmake_graph_path_fingerprint(it->path()); !fp.empty())
              inputs.push_back(std::move(fp));
          }
        }
        ec.clear();
      }

      std::sort(inputs.begin(), inputs.end());
      inputs.erase(std::unique(inputs.begin(), inputs.end()), inputs.end());
      std::ostringstream result;
      result << "config=" << state.configSignature << '\n';
      for (const auto &input : inputs)
        result << input << '\n';
      return result.str();
    }

    bool project_has_registry_lock_dependencies(const fs::path &projectDir)
    {
      const fs::path lockPath = projectDir / "vix.lock";

      if (!fs::exists(lockPath))
        return false;

      std::ifstream ifs(lockPath);
      if (!ifs)
        return false;

      nlohmann::json lock;

      try
      {
        ifs >> lock;
      }
      catch (...)
      {
        return false;
      }

      if (!lock.is_object())
        return false;

      if (!lock.contains("dependencies") || !lock["dependencies"].is_array())
        return false;

      return !lock["dependencies"].empty();
    }

    bool project_registry_deps_installed(const fs::path &projectDir)
    {
      const fs::path vixDir = projectDir / ".vix";
      const fs::path depsDir = vixDir / "deps";
      const fs::path depsCmake = vixDir / "vix_deps.cmake";

      return fs::exists(depsDir) && fs::exists(depsCmake);
    }

    bool run_project_dependency_install(const fs::path &projectDir)
    {
      std::error_code ec;
      const fs::path previous = fs::current_path(ec);
      if (ec)
        return false;

      fs::current_path(projectDir, ec);
      if (ec)
        return false;

      std::ostringstream muted;
      std::streambuf *oldOut = std::cout.rdbuf(muted.rdbuf());
      const int rc = vix::commands::InstallCommand::run({});
      std::cout.rdbuf(oldOut);

      fs::current_path(previous, ec);
      return rc == 0;
    }

    std::vector<std::string> project_declared_dependency_ids(const fs::path &projectDir)
    {
      std::vector<std::string> ids;

      const fs::path lockPath = projectDir / "vix.lock";
      if (fs::exists(lockPath))
      {
        std::ifstream ifs(lockPath);
        if (ifs)
        {
          try
          {
            nlohmann::json lock;
            ifs >> lock;
            if (lock.is_object() && lock.contains("dependencies") && lock["dependencies"].is_array())
            {
              for (const auto &item : lock["dependencies"])
              {
                if (item.is_object() && item.contains("id") && item["id"].is_string())
                  ids.push_back(item["id"].get<std::string>());
              }
            }
          }
          catch (...)
          {
          }
        }
      }

      std::sort(ids.begin(), ids.end());
      ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
      return ids;
    }

    bool script_likely_uses_declared_dependency(const fs::path &projectDir,
                                                const fs::path &cppFile)
    {
      const std::vector<std::string> includePrefixes =
          extract_script_include_prefixes_for_autodeps(cppFile);

      if (includePrefixes.empty())
        return false;

      for (const auto &depId : project_declared_dependency_ids(projectDir))
      {
        if (script_may_use_dep_id(includePrefixes, depId))
          return true;
      }

      return false;
    }

    bool ensure_matching_registry_deps_installed_if_needed(const fs::path &projectDir,
                                                           const fs::path &cppFile)
    {
      if (project_registry_deps_installed(projectDir))
        return true;

      if (!project_has_registry_lock_dependencies(projectDir) &&
          project_declared_dependency_ids(projectDir).empty())
      {
        return true;
      }

      if (!script_likely_uses_declared_dependency(projectDir, cppFile))
        return true;

      if (run_project_dependency_install(projectDir))
        return true;

      error("Dependencies not installed", vix::cli::diagnostics::Category::runtime, std::cerr, {"run: vix install"});
      return false;
    }

    fs::path find_script_project_root(const fs::path &cppFile)
    {
      std::error_code ec;

      fs::path current =
          cppFile.has_parent_path()
              ? fs::absolute(cppFile.parent_path(), ec).lexically_normal()
              : fs::current_path(ec).lexically_normal();

      if (ec)
      {
        current = cppFile.parent_path();
      }

      while (!current.empty())
      {
        if (fs::exists(current / "vix.toml") ||
            fs::exists(current / "vix.lock") ||
            fs::exists(current / "CMakeLists.txt") ||
            fs::exists(current / ".vix" / "vix_deps.cmake") ||
            fs::exists(current / ".vix" / "deps"))
        {
          return current;
        }

        const fs::path parent = current.parent_path();

        if (parent == current)
        {
          break;
        }

        current = parent;
      }

      return cppFile.has_parent_path()
                 ? fs::absolute(cppFile.parent_path()).lexically_normal()
                 : fs::current_path();
    }

    int prepare_legacy_script_sanitizers(Options &opt)
    {
      if (opt.diagnosticMode != DiagnosticMode::None)
      {
        const char *configured = vix::env::legacy::getenv("CXX");
        const std::string compilerName = fs::path{
            configured && *configured ? configured : "c++"}.filename().string();
        bool qualified = compilerName == "c++" ||
            compilerName.find("g++") != std::string::npos ||
            compilerName.find("clang++") != std::string::npos;
        if (!qualified)
        {
#ifndef _WIN32
          vix::engine::process::Command query;
          query.argv = {configured && *configured ? configured : "c++",
                        "-dM", "-E", "-x", "c++", "/dev/null"};
          const auto observed = vix::engine::process::execute(query);
          const auto &macros = observed.output;
          qualified = observed.success() &&
              (macros.find("#define __GNUC__ ") != std::string::npos ||
               macros.find("#define __clang__ 1") != std::string::npos);
#endif
        }
        if (!qualified)
        {
          const bool explicitRequest =
              opt.diagnosticRequest.kind == vix::cli::commands::DiagnosticRequestKind::Explicit ||
              opt.projectDiagnosticRequest.kind == vix::cli::commands::DiagnosticRequestKind::Explicit;
          if (explicitRequest)
          {
            error("Selected C++ compiler cannot be qualified for the requested sanitizer: " +
                      compilerName,
                  vix::cli::diagnostics::Category::toolchain);
            return 2;
          }
          info(std::cerr, "Automatic sanitizers are unavailable for the selected C++ compiler; continuing without instrumentation.");
          opt.diagnosticMode = DiagnosticMode::None;
        }
      }
      return 0;
    }

    int prepare_script_options_common(Options &opt)
    {
      auto sanitizerError = vix::cli::build::validate_raw_sanitizer_options(
          opt.diagnosticMode, opt.compilerArgs);
      if (!sanitizerError)
        sanitizerError = vix::cli::build::validate_raw_sanitizer_options(
            opt.diagnosticMode, opt.linkerArgs);
      if (sanitizerError)
      {
        error(*sanitizerError, vix::cli::diagnostics::Category::arguments);
        return 2;
      }

      if (!ensure_script_exists(opt.cppFile))
        return 1;

      const fs::path projectDir =
          find_script_project_root(opt.cppFile);

      if (!ensure_matching_registry_deps_installed_if_needed(projectDir, opt.cppFile))
        return 1;

      if (opt.autoDeps != AutoDepsMode::None)
        apply_auto_deps_includes_from_deps_folder(opt, projectDir);

      return 0;
    }

    std::string trim_copy(std::string s)
    {
      while (!s.empty() &&
             (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t'))
      {
        s.pop_back();
      }

      std::size_t i = 0;
      while (i < s.size() &&
             (s[i] == '\n' || s[i] == '\r' || s[i] == ' ' || s[i] == '\t'))
      {
        ++i;
      }

      s.erase(0, i);
      return s;
    }

#ifndef _WIN32
    bool set_nonblocking_fd_local(int fd)
    {
      const int flags = ::fcntl(fd, F_GETFL, 0);

      if (flags < 0)
        return false;

      return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
    }

    bool is_runtime_diagnostic_noise_line(std::string_view line) noexcept
    {
      while (!line.empty() &&
             (line.front() == ' ' || line.front() == '\t' || line.front() == '\r'))
      {
        line.remove_prefix(1);
      }

      return line.find("terminate called after throwing") != std::string_view::npos ||
             line.find("terminate called recursively") != std::string_view::npos ||
             line.find("terminate called without an active exception") != std::string_view::npos ||
             line.find("what():") != std::string_view::npos ||
             line.find("Aborted") != std::string_view::npos ||
             line.find("core dumped") != std::string_view::npos;
    }

    std::string drop_runtime_diagnostic_noise_lines(const std::string &chunk)
    {
      std::string visible;
      visible.reserve(chunk.size());

      std::size_t start = 0;

      while (start < chunk.size())
      {
        const std::size_t nl = chunk.find('\n', start);
        const std::size_t end = (nl == std::string::npos) ? chunk.size() : nl + 1;

        std::string_view line(&chunk[start], end - start);

        if (!is_runtime_diagnostic_noise_line(line))
          visible.append(line.data(), line.size());

        start = end;
      }

      return visible;
    }

    void drain_fd_live_local(int fd, std::string &out)
    {
      char buffer[4096];

      while (true)
      {
        const ssize_t n = ::read(fd, buffer, sizeof(buffer));

        if (n > 0)
        {
          const std::string chunk(buffer, static_cast<std::size_t>(n));

          out += chunk;

          const std::string visible =
              drop_runtime_diagnostic_noise_lines(chunk);

          if (!visible.empty())
          {
            std::cout << visible;
            std::cout.flush();
          }

          continue;
        }

        if (n == 0)
          return;

        if (errno == EAGAIN || errno == EWOULDBLOCK)
          return;

        if (errno == EINTR)
          continue;

        return;
      }
    }
#endif

#ifndef _WIN32
    bool handle_error_tip_block_vix(const std::string &log)
    {
      const auto epos = log.find("error:");
      if (epos == std::string::npos)
        return false;

      auto line_end = [&](std::size_t p) -> std::size_t
      {
        const std::size_t n = log.find('\n', p);
        return (n == std::string::npos) ? log.size() : n;
      };

      auto strip_prefix = [](std::string s, const char *pref) -> std::string
      {
        if (s.rfind(pref, 0) == 0)
          s.erase(0, std::strlen(pref));

        while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
          s.erase(0, 1);

        return s;
      };

      const std::size_t eend = line_end(epos);
      std::string eLine = log.substr(epos, eend - epos);

      std::string tipLine;
      const auto tpos = log.find("tip:", eend);
      if (tpos != std::string::npos)
      {
        const std::size_t tend = line_end(tpos);
        tipLine = log.substr(tpos, tend - tpos);
      }

      const std::string msg = strip_prefix(eLine, "error:");
      const std::string tip = tipLine.empty() ? "" : strip_prefix(tipLine, "tip:");

      vix::cli::diagnostics::Diagnostic finding;
      finding.title = msg;
      finding.origin = "script build";
      if (!tip.empty())
        finding.helps.push_back(tip);
      vix::cli::diagnostics::present_diagnostic(
          finding, vix::cli::diagnostics::Category::build, std::cerr);

      return true;
    }

    bool dev_verbose_ui(const Options &opt)
    {
      if (opt.verbose)
        return true;

      const char *lvl = vix::env::legacy::getenv("VIX_LOG_LEVEL");
      if (!lvl || !*lvl)
        return false;

      std::string s(lvl);
      for (auto &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

      return (s == "debug" || s == "trace");
    }
#endif

    bool has_ccache()
    {
#ifdef _WIN32
      return false;
#else
      int code = std::system("ccache --version >/dev/null 2>&1");
      code = normalize_exit_code(code);
      return code == 0;
#endif
    }

    bool cache_is_ninja_build(const fs::path &buildDir)
    {
      std::error_code ec;
      const fs::path cache = buildDir / "CMakeCache.txt";
      if (!fs::exists(cache, ec) || ec)
        return false;

      std::ifstream ifs(cache);
      if (!ifs)
        return false;

      std::string line;
      while (std::getline(ifs, line))
      {
        if (line.rfind("CMAKE_GENERATOR:INTERNAL=", 0) == 0)
          return line.find("Ninja") != std::string::npos;
      }

      return false;
    }

    std::vector<std::string> extract_script_include_prefixes_for_autodeps(const fs::path &cppPath)
    {
      std::vector<std::string> prefixes;

      std::ifstream ifs(cppPath);
      if (!ifs)
        return prefixes;

      std::string line;
      while (std::getline(ifs, line))
      {
        const auto incPos = line.find("#include");
        if (incPos == std::string::npos)
          continue;

        std::size_t start = line.find('<', incPos);
        char closer = '>';

        if (start == std::string::npos)
        {
          start = line.find('"', incPos);
          closer = '"';
        }

        if (start == std::string::npos)
          continue;

        const std::size_t end = line.find(closer, start + 1);
        if (end == std::string::npos || end <= start + 1)
          continue;

        std::string inc = line.substr(start + 1, end - start - 1);
        if (inc.empty())
          continue;

        const auto slash = inc.find('/');
        const std::string prefix = slash == std::string::npos
                                       ? inc
                                       : inc.substr(0, slash);

        if (!prefix.empty())
          prefixes.push_back(prefix);
      }

      std::sort(prefixes.begin(), prefixes.end());
      prefixes.erase(std::unique(prefixes.begin(), prefixes.end()), prefixes.end());

      return prefixes;
    }

    bool script_may_use_dep_id(const std::vector<std::string> &includePrefixes,
                               const std::string &depId)
    {
      if (includePrefixes.empty() || depId.empty())
        return false;

      std::string normalized = depId;
      normalized.erase(std::remove(normalized.begin(), normalized.end(), '@'), normalized.end());

      const auto slash = normalized.find('/');
      const std::string packagePart =
          slash == std::string::npos ? normalized : normalized.substr(slash + 1);

      for (const auto &prefix : includePrefixes)
      {
        if (prefix == normalized)
          return true;

        if (prefix == packagePart)
          return true;
      }

      return false;
    }

    void apply_auto_deps_includes_from_deps_folder(Options &opt, const fs::path &startDir)
    {
      auto already_has_I = [&](const std::string &inc) -> bool
      {
        const std::string flag = "-I" + inc;
        for (const auto &f : opt.scriptFlags)
        {
          if (f == flag)
            return true;
          if (f.rfind("-I", 0) == 0 && f.substr(2) == inc)
            return true;
        }
        return false;
      };

      auto scan_one = [&](const fs::path &baseDir)
      {
        const fs::path depsRoot = baseDir / ".vix" / "deps";
        std::error_code ec;

        if (!fs::exists(depsRoot, ec) || ec)
          return;

        for (auto it = fs::directory_iterator(depsRoot, ec);
             !ec && it != fs::directory_iterator(); ++it)
        {
          if (!it->is_directory())
            continue;

          const fs::path inc = it->path() / "include";
          if (!fs::exists(inc, ec) || ec)
            continue;

          const std::string incStr = inc.string();
          if (!already_has_I(incStr))
            opt.scriptFlags.push_back("-I" + incStr);
        }
      };

      if (opt.autoDeps == AutoDepsMode::Local)
      {
        scan_one(startDir);
        return;
      }

      if (opt.autoDeps == AutoDepsMode::Up)
      {
        fs::path cur = startDir;
        for (;;)
        {
          scan_one(cur);

          std::error_code ec;
          fs::path parent = cur.parent_path();
          if (parent.empty() || parent == cur)
            break;

          if (fs::equivalent(parent, cur, ec) && !ec)
            break;

          cur = parent;
        }

      }
    }

    bool ensure_script_exists(const fs::path &script)
    {
      if (fs::exists(script))
        return true;

      error("C++ file not found: " + script.string());
      return false;
    }

    int configure_script_project(const Options &opt, const ScriptProjectState &state)
    {
      if (!state.needConfigure)
        return 0;

      vix::engine::process::Command configureCommand;
      configureCommand.argv = {"cmake", "-S", ".", "-B", state.buildDir.string(), "-G", "Ninja",
                               opt.preset == "release" ? "-DCMAKE_BUILD_TYPE=Release"
                                                       : "-DCMAKE_BUILD_TYPE=Debug"};
      configureCommand.workingDirectory = state.projectDir;
      configureCommand.mergeStdErr = false;
      if (has_ccache())
      {
        configureCommand.argv.emplace_back("-DCMAKE_CXX_COMPILER_LAUNCHER=ccache");
        configureCommand.argv.emplace_back("-DCMAKE_C_COMPILER_LAUNCHER=ccache");
      }
      configureCommand.argv.emplace_back(want_any_sanitizer(opt.diagnosticMode)
          ? "-DVIX_ENABLE_SANITIZERS=ON" : "-DVIX_ENABLE_SANITIZERS=OFF");
      if (want_any_sanitizer(opt.diagnosticMode))
        configureCommand.argv.emplace_back("-DVIX_SANITIZER_MODE=" +
            sanitizer_mode_string(opt.diagnosticMode));

      if (vix::env::legacy::getenv("VIX_PROCESS_DEBUG"))
      {
        std::cerr << "[vix:process] script configure in " << state.projectDir << "\n";
      }
      vix::engine::process::ObservationOptions observationOptions;
      observationOptions.retainedBytes = 16 * 1024 * 1024;
      observationOptions.ownProcessGroup = true;
      observationOptions.forwardInterrupts = true;
      const auto observed = vix::engine::process::observe(configureCommand, observationOptions);
      const int code = observed.interrupted ? 130 :
          (!observed.started ? 127 :
           (!observed.captureComplete || !observed.evidenceComplete || observed.sinkClosed) &&
                   observed.exitCode == 0 ? 1 : observed.exitCode);

      {
        std::ofstream logOut(
            state.configureLogPath,
            std::ios::binary | std::ios::trunc);

        if (logOut)
        {
          logOut << observed.stdoutEvidence << observed.stderrEvidence;
          if (!observed.errorMessage.empty())
            logOut << observed.errorMessage << '\n';
        }
      }

      if (code == 0)
      {
        (void)text::write_text_file(state.sigFile, state.configSignature);
        return 0;
      }

      std::ifstream ifs(state.configureLogPath);
      std::string logContent;

      if (ifs)
      {
        std::ostringstream ss;
        ss << ifs.rdbuf();
        logContent = ss.str();
      }

      if (observed.interrupted)
      {
        info(std::cerr, "Cancelled configuring script (SIGINT).");
        return code;
      }

      bool handled = false;

      if (!logContent.empty())
      {
        handled = vix::cli::ErrorHandler::printBuildErrors(
            logContent,
            state.script,
            "Script configure failed");
      }

      if (!handled)
      {
        error("Script configure failed.", vix::cli::diagnostics::Category::runtime, std::cerr, {"CMake output was captured in:"});
        step(state.configureLogPath.string());
      }

      handle_runtime_exit_code(code, "Script configure failed", handled);
      return code;
    }

    bool can_skip_build(const Options &opt, const ScriptProjectState &state)
    {
#ifdef _WIN32
      (void)opt;
      (void)state;
      return false;
#else
      (void)opt;
      if (state.needConfigure || !fs::exists(state.exePath))
        return false;

      // The stored graph includes depfiles for every compiled target and the
      // imported link artifacts, rather than only the final executable's TU.
      const std::string previous = text::read_text_file_or_empty(state.graphFingerprintFile);
      const bool hit = !previous.empty() && previous == make_cmake_graph_fingerprint(state);
      if (opt.traceCache)
        std::cerr << "cmake graph cache: " << (hit ? "hit" : "miss") << "\n";
      return hit;
#endif
    }

    int build_script_project(const Options &opt, const ScriptProjectState &state)
    {
      if (state.skipBuild)
        return 0;

      vix::engine::process::Command buildCommand;
      buildCommand.argv = {"cmake", "--build", state.buildDir.string(), "--target", state.targetName};
      buildCommand.workingDirectory = state.projectDir;
      buildCommand.mergeStdErr = true;
#ifdef _WIN32
      if (opt.jobs > 0)
      {
        buildCommand.argv.emplace_back("--parallel");
        buildCommand.argv.emplace_back(std::to_string(opt.jobs));
      }
#else
      buildCommand.argv.insert(buildCommand.argv.end(), {"--", "-d", "keepdepfile"});
      if (opt.jobs > 0)
      {
        buildCommand.argv.emplace_back("-j");
        buildCommand.argv.emplace_back(std::to_string(opt.jobs));
      }
#endif
      std::ofstream logOut(state.buildLogPath, std::ios::binary | std::ios::trunc);
      if (!logOut)
      {
        error("Unable to open standalone build log.");
        return 1;
      }
      vix::engine::process::ObservationOptions observationOptions;
      observationOptions.retainedBytes = 64 * 1024;
      observationOptions.ownProcessGroup = true;
      observationOptions.forwardInterrupts = true;
      observationOptions.sink.context = &logOut;
      observationOptions.sink.write = [](void *context,
          vix::engine::process::OutputStream, std::string_view bytes) noexcept
      {
        auto &file = *static_cast<std::ofstream *>(context);
        file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        return file.good();
      };
      const auto observed = vix::engine::process::observe(buildCommand, observationOptions);
      logOut.flush();
      if (!observed.errorMessage.empty())
        logOut << observed.errorMessage << '\n';
      const int code = observed.interrupted ? 130 :
          (!observed.started ? 127 :
           (!observed.captureComplete || observed.sinkClosed || !logOut.good()) &&
                   observed.exitCode == 0 ? 1 : observed.exitCode);
      logOut.close();

      if (code == 0)
      {
        (void)text::write_text_file(state.graphFingerprintFile,
                                    make_cmake_graph_fingerprint(state));
        return 0;
      }

      std::ifstream ifs(state.buildLogPath);
      std::string logContent;

      if (ifs)
      {
        std::ostringstream logStream;
        logStream << ifs.rdbuf();
        logContent = logStream.str();
      }

      if (observed.interrupted)
      {
        info(std::cerr, "Cancelled building script (SIGINT).");
        return code;
      }

      bool handled = false;

      if (!logContent.empty())
      {
        handled = vix::cli::ErrorHandler::printBuildErrors(
            logContent,
            state.script,
            "Script build failed");
      }
      else
      {
        error("Script build failed (no compiler log captured).");
      }

      handle_runtime_exit_code(code, "Script build failed", handled);
      return code;
    }

    int ensure_script_executable_exists(const ScriptProjectState &state)
    {
      if (fs::exists(state.exePath))
        return 0;

      error("Script binary not found: " + state.exePath.string());
      return 1;
    }

#ifndef _WIN32
    int run_script_binary_posix(const Options &opt, const ScriptProjectState &state)
    {
      // A script using vix::io (stdin/stdout) needs stdin forwarded just like
      // a plain script. Only true long-lived server apps should suppress passthrough.
      // Use forceServerLike to distinguish: if the user didn't explicitly say
      // --force-server, treat any non-watch script as interactive (passthrough).
      const bool isInteractive = !opt.forceServerLike || !state.useVixRuntime;

      std::string cmdRun = "VIX_STDOUT_MODE=line " + quote(state.exePath.string());
      cmdRun += join_quoted_args_local(opt.runArgs);
      cmdRun = wrap_with_cwd_if_needed(opt, cmdRun);

      const bool useSanRuntime = want_any_sanitizer(opt.diagnosticMode);

      RuntimeLaunch launch;
      launch.arguments.push_back(fs::absolute(state.exePath).string());
      launch.arguments.insert(launch.arguments.end(), opt.runArgs.begin(), opt.runArgs.end());
      launch.cwd = normalize_cwd_if_needed(opt.cwd);
      launch.verboseEvidence = opt.verbose;
      launch.lineBufferedVixOutput = true;
      launch.diagnosticMode = opt.diagnosticMode;

      LiveRunResult rr = run_cmd_live_filtered_capture(
          cmdRun,
          "",
          isInteractive,
          effective_timeout_sec(opt),
          useSanRuntime,
          false, {}, {}, &launch);

      int runCode = normalize_exit_code(rr.exitCode);
      if (rr.failureHandled)
        return runCode;

      std::string out = rr.stdoutText;
      std::string err = rr.stderrText;

      const std::string outT = trim_copy(out);
      const std::string errT = trim_copy(err);

      if (!outT.empty() && outT == errT)
      {
        err.clear();
      }
      else if (!outT.empty() && !errT.empty())
      {
        if (outT.find(errT) != std::string::npos)
          err.clear();
        else if (errT.find(outT) != std::string::npos)
          out.clear();
      }

      std::string runtimeLog;
      runtimeLog.reserve(out.size() + err.size() + 1);

      if (!out.empty())
        runtimeLog += out;

      if (!err.empty())
      {
        if (!runtimeLog.empty() && runtimeLog.back() != '\n')
          runtimeLog.push_back('\n');
        runtimeLog += err;
      }

      const bool interruptedBySigint = rr.userInterrupted;

      const bool stoppedByDesktopOrSupervisor =
          opt.forceServerLike &&
          ((rr.terminatedBySignal &&
            (rr.termSignal == SIGTERM || rr.termSignal == SIGHUP)) ||
           runCode == 143 ||
           runCode == 129);

      if (interruptedBySigint)
      {
        info(std::cerr, "Cancelled running program (SIGINT).");
        return 130;
      }

      if (stoppedByDesktopOrSupervisor)
      {
        return 0;
      }
      const vix::cli::errors::RuntimeCrashEvidence evidence{
          rr.terminatedBySignal,
          rr.termSignal};
      const bool hasRuntimeEvidence =
          vix::cli::errors::RawLogDetectors::hasAuthoritativeRuntimeEvidence(
              runtimeLog,
              evidence);

      if (runCode == 0 && !hasRuntimeEvidence)
        emit_captured_program_output(rr);

      const bool noOutput =
          trim_copy(rr.stdoutText).empty() &&
          trim_copy(rr.stderrText).empty();

      if (runCode == 0 && !hasRuntimeEvidence && noOutput)
      {
        if (!opt.quiet || ::isatty(STDOUT_FILENO) != 0)
          vix::cli::style::hint("Program exited successfully (code 0) but produced no output.");

        return 0;
      }

      if (runCode != 0 || hasRuntimeEvidence)
      {
        if (runCode == 0 && hasRuntimeEvidence)
          runCode = 1;

        bool handled = false;

        if (!runtimeLog.empty())
        {
          if (hasRuntimeEvidence)
            handled = handle_error_tip_block_vix(runtimeLog);

          const bool maybeRuntimeCrash =
              !handled &&
              vix::cli::errors::RawLogDetectors::hasAuthoritativeRuntimeEvidence(
                  runtimeLog,
                  evidence);

          if (maybeRuntimeCrash)
          {
            handled = vix::cli::errors::RawLogDetectors::handleRuntimeCrash(
                runtimeLog,
                state.script,
                "Script execution failed",
                evidence);

            if (!handled &&
                vix::cli::errors::RawLogDetectors::handleKnownRunFailure(runtimeLog, state.script))
            {
              handled = true;
            }
          }

          if (!handled && !rr.printed_live)
            std::cerr << runtimeLog << "\n";
        }

        const bool already = handled || rr.printed_live;
        handle_runtime_exit_code(runCode, "Script execution failed", already, true);

        if (already && runCode > 0 && runCode != 130)
          return -runCode;

        return runCode;
      }

      return 0;
    }
#else
    int run_script_binary_windows(const Options &opt, const ScriptProjectState &state)
    {
      RuntimeLaunch launch;
      launch.arguments.push_back(fs::absolute(state.exePath).string());
      launch.arguments.insert(launch.arguments.end(), opt.runArgs.begin(), opt.runArgs.end());
      launch.cwd = normalize_cwd_if_needed(opt.cwd);
      launch.lineBufferedVixOutput = true;
      launch.verboseEvidence = opt.verbose;
      const LiveRunResult rr = run_cmd_live_filtered_capture(
          {}, {}, true, effective_timeout_sec(opt), want_any_sanitizer(opt.diagnosticMode),
          false, {}, {}, &launch);
      if (rr.failureHandled) return rr.exitCode;

      if (rr.userInterrupted)
      {
        info(std::cerr, "Cancelled running program (SIGINT).");
        return 130;
      }

      int runCode = normalize_exit_code(rr.exitCode);

      if (runCode != 0)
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
          handled = vix::cli::errors::RawLogDetectors::handleRuntimeCrash(
              log,
              state.script,
              "Script execution failed",
              evidence);

          if (!handled &&
              vix::cli::errors::RawLogDetectors::handleKnownRunFailure(log, state.script))
          {
            handled = true;
          }

          if (!handled && !rr.printed_live)
            std::cerr << log << "\n";
        }

        handle_runtime_exit_code(runCode, "Script execution failed", handled, true);
        return runCode;
      }

      emit_captured_program_output(rr);

      return 0;
    }
#endif

    int materialize_cmake_script_project(const Options &opt, const ScriptProjectState &state)
    {
      std::error_code ec;
      fs::create_directories(state.projectDir, ec);
      if (ec)
      {
        error("Failed to create script project directory.");
        return 1;
      }

      const std::string cmakeText = make_script_cmakelists(
          state.exeName,
          state.script,
          state.useVixRuntime,
          opt.scriptFlags,
          opt.compilerArgs,
          opt.linkerArgs);

      if (text::read_text_file_or_empty(state.cmakeLists) != cmakeText)
      {
        std::ofstream out(state.cmakeLists, std::ios::trunc);
        if (!out)
        {
          error("Failed to write generated CMakeLists.txt.");
          return 1;
        }

        out << cmakeText;

        if (!out)
        {
          error("Failed to write generated CMakeLists.txt completely.");
          return 1;
        }
      }

      return 0;
    }

    void compute_need_configure(ScriptProjectState &state)
    {
      state.needConfigure = true;

      std::error_code ec{};
      if (fs::exists(state.buildDir / "CMakeCache.txt", ec) && !ec)
      {
        const std::string oldSig = text::read_text_file_or_empty(state.sigFile);
        if (!oldSig.empty() && oldSig == state.configSignature)
          state.needConfigure = false;
      }

      if (!cache_is_ninja_build(state.buildDir))
      {
        std::error_code rmEc;
        fs::remove_all(state.buildDir, rmEc);
        state.needConfigure = true;
      }
    }

    int configure_and_build_script(Options &o, ScriptProjectState &state)
    {
      const int materializeCode = materialize_cmake_script_project(o, state);
      if (materializeCode != 0)
        return materializeCode;

      compute_need_configure(state);

      if (o.clean)
      {
        std::error_code ec;
        fs::remove_all(state.buildDir, ec);
        fs::remove(state.sigFile, ec);

        const int rematerializeCode = materialize_cmake_script_project(o, state);
        if (rematerializeCode != 0)
          return rematerializeCode;

        state.needConfigure = true;
        state.skipBuild = false;
      }

      const int cfgCode = configure_script_project(o, state);
      if (cfgCode != 0)
        return cfgCode;

      state.skipBuild = can_skip_build(o, state);

      const int buildCode = build_script_project(o, state);
      if (buildCode != 0)
        return buildCode;

      return ensure_script_executable_exists(state);
    }

    const char *script_fallback_reason_name(ScriptFallbackReason reason) noexcept
    {
      switch (reason)
      {
      case ScriptFallbackReason::None:
        return "none";
      case ScriptFallbackReason::UsesCompiledDeps:
        return "uses compiled dependencies";
      case ScriptFallbackReason::UsesVixRuntime:
        return "uses Vix runtime without direct installation";
      case ScriptFallbackReason::RequiresCMakeTargets:
        return "requires CMake targets";
      case ScriptFallbackReason::UnsupportedFlags:
        return "unsupported compiler flags";
      case ScriptFallbackReason::UnsupportedLayout:
        return "unsupported layout";
      case ScriptFallbackReason::Unknown:
        return "unknown";
      }

      return "unknown";
    }

    bool trace_script_strategy_enabled(const Options &opt)
    {
      if (opt.verbose)
        return true;

      return opt.traceCache;
    }

    void print_cmake_fallback_trace(const Options &opt, const ScriptProbeResult &probe)
    {
      if (!trace_script_strategy_enabled(opt))
        return;

      std::cerr << "script strategy: cmake fallback\n";
      std::cerr << "fallback reason: "
                << script_fallback_reason_name(probe.fallbackReason) << "\n";
    }

    int build_script_executable_internal(
        const Options &opt,
        fs::path &exePath,
        std::vector<fs::path> *watchInputs,
        ScriptBuildObservation *observation)
    {
      if (observation) *observation = {};
      Options o = opt;

      const int prepCode = prepare_script_options_common(o);
      if (prepCode != 0)
        return prepCode;

      const ScriptProbeResult probe = probe_single_cpp_script(o);
      if (!probe.sdkDiagnostic.empty())
      {
        error("Selected native SDK metadata is unavailable: " + probe.sdkDiagnostic,
              vix::cli::diagnostics::Category::toolchain);
        return 1;
      }

      if (script_can_use_direct_compile(probe) && probe.sdkUsage && probe.sdkUsage->nativeProject)
        return build_native_script_artifact(o, probe, exePath, watchInputs, observation);

      // Native SDK builds delegate toolchain and sanitizer admission to Engine.
      if (const auto prepared = prepare_legacy_script_sanitizers(o); prepared != 0) return prepared;

      if (script_can_use_direct_compile(probe))
      {
        if (observation)
        {
          observation->direct = true;
          observation->sdkUsage = probe.sdkUsage;
        }
        const DirectScriptPlan directPlan = make_direct_script_plan(o, probe);

        if (watchInputs)
        {
          watchInputs->clear();
          watchInputs->push_back(directPlan.scriptPath);
          auto append_fingerprint_path = [&](const std::string &fingerprint)
          {
            const std::size_t separator = fingerprint.find('|');
            if (separator != std::string::npos)
              watchInputs->emplace_back(fingerprint.substr(0, separator));
          };
          for (const std::string &fingerprint : directPlan.fingerprint.headerFingerprints)
            append_fingerprint_path(fingerprint);
        }

        const int buildCode = build_direct_script_artifact(
            o, directPlan,
            observation ? &observation->compileStarted : nullptr);
        if (buildCode != 0)
          return buildCode;

        if (watchInputs)
        {
          const auto dependencies =
              vix::engine::read_dependency_file(directPlan.cacheDir / "dependencies.d");
          if (dependencies)
          {
            for (const auto &dependency : dependencies->dependencies)
              if (dependency != directPlan.scriptPath)
                watchInputs->push_back(dependency);
          }
        }

        exePath = directPlan.binaryPath;
        return 0;
      }

      print_cmake_fallback_trace(o, probe);
      const CMakeScriptPlan cmakePlan = make_cmake_script_plan(o, probe);
      ScriptProjectState state = make_state_from_cmake_plan(cmakePlan);

      if (o.clean)
      {
        std::error_code ec;
        fs::remove_all(state.buildDir, ec);
        fs::remove(state.sigFile, ec);
        state.needConfigure = true;
        state.skipBuild = false;
      }

      const int code = configure_and_build_script(o, state);

      if (code == 0 && watchInputs)
        *watchInputs = cmake_script_watch_inputs(state);
      if (code != 0)
        return code;

      exePath = state.exePath;
      return 0;
    }

    unsigned long long fnv1a_64(const std::string &input)
    {
      constexpr unsigned long long offset = 14695981039346656037ULL;
      constexpr unsigned long long prime = 1099511628211ULL;

      unsigned long long hash = offset;
      for (char c : input)
      {
        const unsigned char uc = static_cast<unsigned char>(c);
        hash ^= static_cast<unsigned long long>(uc);
        hash *= prime;
      }

      return hash;
    }

    std::string hex_u64(unsigned long long value)
    {
      static constexpr char digits[] = "0123456789abcdef";
      std::string out(16, '0');

      for (int i = 15; i >= 0; --i)
      {
        out[static_cast<std::size_t>(i)] = digits[value & 0xF];
        value >>= 4ULL;
      }

      return out;
    }

  } // namespace

  int prepare_standalone_source_options(Options &opt)
  { return prepare_script_options_common(opt); }

  CMakeScriptPlan make_cmake_script_plan(
      const Options &opt,
      const ScriptProbeResult &probe)
  {
    CMakeScriptPlan plan{};

    plan.scriptPath = fs::absolute(opt.cppFile).lexically_normal();
    plan.exeName = plan.scriptPath.stem().string();
    plan.scriptsRoot = get_scripts_root(opt.localCache);

    const std::string scriptCacheKey = hex_u64(
        fnv1a_64("script-cache:" + plan.scriptPath.string()));

    plan.projectDir = plan.scriptsRoot / scriptCacheKey;
    plan.cmakeListsPath = plan.projectDir / "CMakeLists.txt";
    const std::string profile = opt.preset == "release" ? "release" : "debug";
    plan.buildDir = plan.projectDir / ("build-ninja-" + profile);
    plan.signatureFile = plan.projectDir / (".vix-config-" + profile + ".sig");
    plan.configureLogPath = plan.projectDir / "configure.log";
    plan.buildLogPath = plan.projectDir / "build.log";

    plan.targetName =
        make_script_cmake_target_name(
            plan.exeName,
            plan.scriptPath);

    plan.useVixRuntime =
        probe.usesVixRuntime ||
        script_uses_vix(plan.scriptPath);

    plan.exePath = plan.buildDir / plan.exeName;
#ifdef _WIN32
    plan.exePath += ".exe";
#endif

    plan.configSignature = make_script_config_signature(
        plan.useVixRuntime,
        opt.diagnosticMode,
        opt.scriptFlags,
        opt.compilerArgs,
        opt.linkerArgs) + ";profile=" + profile;
    plan.dependencyRoots = probe.compiledDepPaths;
    // ScriptCMake can discover manifest dependencies independently of the
    // include probe. Include that metadata-owned root in the graph snapshot.
    const fs::path manifestDeps = plan.scriptPath.parent_path() / ".vix" / "deps";
    std::error_code depsEc;
    if (fs::exists(manifestDeps, depsEc) && !depsEc)
      plan.dependencyRoots.push_back(manifestDeps);

    plan.shouldConfigure = true;
    plan.shouldBuild = true;
    plan.shouldRun = true;
    plan.passthroughRuntime = false;
    plan.effectiveTimeoutSec = effective_timeout_sec(opt);

    std::error_code ec;
    fs::create_directories(plan.scriptsRoot, ec);
    fs::create_directories(plan.projectDir, ec);

    return plan;
  }

  int run_single_cpp_cmake(const Options &opt, const CMakeScriptPlan &plan)
  {
    Options o = opt;
    ScriptProjectState state = make_state_from_cmake_plan(plan);

    const int code = configure_and_build_script(o, state);

    if (code == 130)
      return 130;

    if (code != 0)
      return code;

#ifdef _WIN32
    return run_script_binary_windows(o, state);
#else
    return run_script_binary_posix(o, state);
#endif
  }

  int run_single_cpp(const Options &opt)
  {
    Options o = opt;

    const int prepCode = prepare_script_options_common(o);
    if (prepCode != 0)
      return prepCode;

    const ScriptProbeResult probe = probe_single_cpp_script(o);
    if (!probe.sdkDiagnostic.empty())
    {
      error("Selected native SDK metadata is unavailable: " + probe.sdkDiagnostic,
            vix::cli::diagnostics::Category::toolchain);
      return 1;
    }

    if (script_can_use_direct_compile(probe) && probe.sdkUsage && probe.sdkUsage->nativeProject)
      return run_native_script(o, probe);

    // Native SDK builds delegate toolchain and sanitizer admission to Engine.
    if (const auto prepared = prepare_legacy_script_sanitizers(o); prepared != 0) return prepared;

    if (script_can_use_direct_compile(probe))
    {
      const DirectScriptPlan directPlan = make_direct_script_plan(o, probe);
      return run_single_cpp_direct(o, directPlan);
    }

    print_cmake_fallback_trace(o, probe);
    const CMakeScriptPlan cmakePlan = make_cmake_script_plan(o, probe);
    return run_single_cpp_cmake(o, cmakePlan);
  }

  int build_script_executable(
      const Options &opt,
      std::filesystem::path &exePath,
      std::vector<std::filesystem::path> *watchInputs,
      ScriptBuildObservation *observation)
  {
    return build_script_executable_internal(opt, exePath, watchInputs, observation);
  }

  int run_single_cpp_watch(const Options &opt)
  {
    using namespace std::chrono_literals;
    namespace fs = std::filesystem;

#ifndef _WIN32
    using Clock = std::chrono::steady_clock;
#endif

    const fs::path script = opt.cppFile;
    if (!fs::exists(script))
    {
      error("C++ file not found: " + script.string());
      return 1;
    }

    struct WatchState { bool exists; fs::file_time_type write; std::uintmax_t size; };
    std::unordered_map<std::string, WatchState> watched;
    auto refresh_watched_inputs = [&](const std::vector<fs::path> &inputs)
    {
      watched.clear();
      for (const fs::path &input : inputs)
      {
        std::error_code inputEc;
        const fs::path path = fs::absolute(input, inputEc).lexically_normal();
        if (inputEc)
          continue;
        const bool exists = fs::is_regular_file(path, inputEc) && !inputEc;
        const auto write = exists ? fs::last_write_time(path, inputEc) : fs::file_time_type{};
        const auto size = exists && !inputEc ? fs::file_size(path, inputEc) : 0;
        watched.emplace(path.generic_string(), WatchState{exists && !inputEc, write, size});
      }
    };
    // A watch event is consumed at the point at which it is accepted, not at
    // the end of the subsequent build.  Otherwise the old child can be slow
    // to exit and repeatedly observe the same filesystem state.
    auto accept_watched_change = [&]()
    {
      std::vector<fs::path> inputs;
      inputs.reserve(watched.size());
      for (const auto &[key, _] : watched)
        inputs.emplace_back(key);
      refresh_watched_inputs(inputs);
    };
    // Keep the accepted-generation baseline for inputs which remain in the
    // dependency graph.  A write made while the compiler is running must
    // therefore remain visible after a successful build.  Newly discovered
    // dependencies have no earlier generation to compare with and start at
    // their current state.
    auto update_watched_inputs_after_build = [&](const std::vector<fs::path> &inputs)
    {
      const auto previous = watched;
      refresh_watched_inputs(inputs);
      for (auto &[key, snapshot] : watched)
      {
        const auto it = previous.find(key);
        if (it != previous.end())
          snapshot = it->second;
      }
    };
    auto watched_inputs_changed = [&]()
    {
      for (const auto &[key, before] : watched)
      {
        std::error_code inputEc;
        const fs::path path(key);
        const bool exists = fs::is_regular_file(path, inputEc) && !inputEc;
        const auto write = exists ? fs::last_write_time(path, inputEc) : fs::file_time_type{};
        const auto size = exists && !inputEc ? fs::file_size(path, inputEc) : 0;
        if (before.exists != (exists && !inputEc) ||
            (exists && !inputEc && (before.write != write || before.size != size)))
          return true;
      }
      return false;
    };
    refresh_watched_inputs({script});

    const bool usesVixRuntime = script_uses_vix(script);
    const bool hasForceServer = opt.forceServerLike;
    const bool hasForceScript = opt.forceScriptLike;
    bool dynamicServerLike = usesVixRuntime;
    bool rebuildRequested = false;

    auto final_is_server = [&](bool runtimeGuess) -> bool
    {
      if (hasForceServer && hasForceScript)
        return true;
      if (hasForceServer)
        return true;
      if (hasForceScript)
        return false;
      return runtimeGuess;
    };

    auto kind_label = [&](bool runtimeGuess) -> std::string
    {
      return final_is_server(runtimeGuess) ? "dev server" : "script";
    };

    const std::string scriptDisplay = opt.verbose
                                          ? script.string()
                                          : script.filename().string();
    std::cout << "Watching " << scriptDisplay << "\n" << std::flush;

#ifdef _WIN32
    std::error_code ec;
    auto lastWrite = fs::last_write_time(script, ec);
    if (ec)
    {
      error("Unable to read last_write_time for: " + script.string());
      return 1;
    }
    while (true)
    {
      const auto start = std::chrono::steady_clock::now();
      int code = run_single_cpp(opt);
      const auto end = std::chrono::steady_clock::now();
      const auto ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();

      if (!hasForceServer && !hasForceScript)
      {
        bool runtimeGuess = dynamicServerLike;
        const bool longLived = (ms >= 500);

        if (longLived && !runtimeGuess)
          runtimeGuess = true;
        if (!longLived && runtimeGuess && code == 0)
          runtimeGuess = false;

        dynamicServerLike = runtimeGuess;
      }

      if (code != 0)
      {
        const std::string label = kind_label(dynamicServerLike);
        info("Last " + label + " run exited with status " + std::to_string(code) + "; waiting for changes.");
      }

      for (;;)
      {
        std::this_thread::sleep_for(500ms);

        auto nowWrite = fs::last_write_time(script, ec);
        if (ec)
        {
          error("Error reading last_write_time during watch loop.");
          return 1;
        }

        if (nowWrite != lastWrite)
        {
          lastWrite = nowWrite;
          rebuildRequested = true;
          break;
        }
      }
    }

    return 0;
#else
    SingleCppWatchSignalGuard signalGuard;
    while (true)
    {
      if (g_single_cpp_watch_interrupted)
        return 0;

      const bool isRebuild = rebuildRequested;
      rebuildRequested = false;
      const auto buildStart = Clock::now();
      SingleFileBuildPresentation presentation(script);
      if (isRebuild)
        presentation.start();

      fs::path exePath;
      std::vector<fs::path> buildInputs;
      int buildCode = build_script_executable(opt, exePath, &buildInputs);
      const auto buildDuration = std::chrono::duration_cast<std::chrono::milliseconds>(
          Clock::now() - buildStart);
      presentation.finish();
      if (buildCode == 130)
        return 130;
      if (buildCode != 0)
      {
        // Keep the last successful dependency set while a rebuild fails.
        // A failed direct-compile probe may omit a just-deleted header; replacing
        // the set with that partial probe would make recreating the header
        // invisible and prevent automatic recovery.
        if (opt.verbose)
          error("Last " + kind_label(dynamicServerLike) +
                " build failed (exit code " + std::to_string(buildCode) + ").");
        std::cout << std::flush;

        for (;;)
        {
          std::this_thread::sleep_for(500ms);

          if (g_single_cpp_watch_interrupted)
            return 0;

          if (watched_inputs_changed())
          {
            accept_watched_change();
            rebuildRequested = true;
            break;
          }
        }
        continue;
      }

      if (!buildInputs.empty())
        update_watched_inputs_after_build(buildInputs);

      // Do not run an executable produced from a superseded input snapshot.
      // This is a distinct later generation, not the event that started this
      // build, because that event was consumed before stopping the child.
      if (watched_inputs_changed())
      {
        accept_watched_change();
        rebuildRequested = true;
        continue;
      }

      if (isRebuild)
      {
        std::cout << "Rebuilt " << script.filename().string()
                  << " in ";
        vix::cli::build::write_build_duration(
            std::cout,
            buildDuration.count());
        std::cout << "\n" << std::flush;
      }

      const auto childStart = Clock::now();

      int gate[2] = {-1, -1};
      if (::pipe(gate) != 0)
      {
        error("Failed to create restart gate pipe.");
        return 1;
      }

      int outputPipe[2] = {-1, -1};

      if (::pipe(outputPipe) != 0)
      {
        error("Failed to create dev output pipe.");
        ::close(gate[0]);
        ::close(gate[1]);
        return 1;
      }

      ChildSetupPipe setup;
      if (!setup.valid())
      {
        ::close(gate[0]); ::close(gate[1]);
        ::close(outputPipe[0]); ::close(outputPipe[1]);
        error("Unable to create child setup pipe"); return 1;
      }
      const std::string runCwd = opt.cwd.empty() ? std::string{} : normalize_cwd_if_needed(opt.cwd);
      std::vector<std::string> argvStr{exePath.string()};
      for (const auto &a : opt.runArgs) if (!a.empty()) argvStr.push_back(a);
      std::vector<char *> argv;
      for (auto &a : argvStr) argv.push_back(a.data());
      argv.push_back(nullptr);
      pid_t pid = fork();
      if (pid < 0)
      {
        error("Failed to fork() for dev process.");

        ::close(outputPipe[0]);
        ::close(outputPipe[1]);
        ::close(gate[0]);
        ::close(gate[1]);

        return 1;
      }

      if (pid == 0)
      {
        setup.child();
        ::close(outputPipe[0]);
        if (::dup2(outputPipe[1], STDOUT_FILENO) < 0) setup.fail(SetupStage::stdout_redirect, errno);
        if (::dup2(outputPipe[1], STDERR_FILENO) < 0) setup.fail(SetupStage::stderr_redirect, errno);

        ::close(outputPipe[1]);
        ::close(gate[1]);

        char b = 0;
        ssize_t n;
        do { n = ::read(gate[0], &b, 1); } while (n < 0 && errno == EINTR);
        if (n != 1) setup.fail(SetupStage::gate, n < 0 ? errno : EPIPE);
        ::close(gate[0]);
        if (::setenv("VIX_STDOUT_MODE", "line", 1) != 0 || ::setenv("VIX_MODE", "dev", 1) != 0)
          setup.fail(SetupStage::environment, errno);
        apply_sanitizer_env_if_needed(opt.diagnosticMode);
        if (!runCwd.empty() && ::chdir(runCwd.c_str()) != 0)
          setup.fail(SetupStage::directory, errno);
        ::execv(argv[0], argv.data());
        setup.fail(SetupStage::execute, errno);
      }

      setup.parent();
      ::close(gate[0]);
      ::close(outputPipe[1]);

      set_nonblocking_fd_local(outputPipe[0]);

      std::string runtimeLog;

      bool needRestart = false;
      bool running = true;

      if (opt.verbose)
      {
        const bool isServer = final_is_server(dynamicServerLike);
        const std::string kind = isServer ? "Dev server" : "Script";
        info(std::string("🏃 ") + kind + " started (pid=" + std::to_string(pid) + ")");
      }

      const ssize_t w = ::write(gate[1], "1", 1);
      if (w < 0)
        error(std::string("restart gate write failed: ") + std::strerror(errno));

      ::close(gate[1]);
      bool setupFailed = false;

      while (running)
      {
        std::this_thread::sleep_for(300ms);

        drain_fd_live_local(outputPipe[0], runtimeLog);

        if (g_single_cpp_watch_interrupted)
        {
          (void)::kill(pid, SIGINT);
          int status = 0;
          while (::waitpid(pid, &status, 0) < 0 && errno == EINTR)
          {
          }
          drain_fd_live_local(outputPipe[0], runtimeLog);
          ::close(outputPipe[0]);
          return 0;
        }

        if (watched_inputs_changed())
        {
          accept_watched_change();
          rebuildRequested = true;
          needRestart = true;

          if (kill(pid, SIGINT) != 0)
          {
          }
        }

        int status = 0;
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid)
        {
          setupFailed = present_setup_failure(setup);
          const auto childEnd = Clock::now();
          const auto ms =
              std::chrono::duration_cast<std::chrono::milliseconds>(childEnd - childStart).count();

          int exitCode = 0;
          if (WIFEXITED(status))
            exitCode = WEXITSTATUS(status);
          else if (WIFSIGNALED(status))
            exitCode = 128 + WTERMSIG(status);

          if (!hasForceServer && !hasForceScript)
          {
            bool runtimeGuess = dynamicServerLike;
            const bool longLived = (ms >= 500);

            if (longLived && !runtimeGuess)
              runtimeGuess = true;
            if (!longLived && runtimeGuess && exitCode == 0)
              runtimeGuess = false;

            dynamicServerLike = runtimeGuess;
          }

          const bool isServer = final_is_server(dynamicServerLike);
          const std::string label = isServer ? "dev server" : "script";

          if (needRestart)
          {
            drain_fd_live_local(outputPipe[0], runtimeLog);
            ::close(outputPipe[0]);
            break;
          }

          drain_fd_live_local(outputPipe[0], runtimeLog);
          ::close(outputPipe[0]);

          if (exitCode != 0 && !setupFailed)
          {
            bool handled = false;
            const vix::cli::errors::RuntimeCrashEvidence evidence{
                WIFSIGNALED(status),
                WIFSIGNALED(status) ? WTERMSIG(status) : 0};

            if (vix::cli::errors::RawLogDetectors::hasAuthoritativeRuntimeEvidence(
                    runtimeLog,
                    evidence))
            {
              handled = vix::cli::errors::RawLogDetectors::handleRuntimeCrash(
                  runtimeLog,
                  script,
                  label + " exited with code " + std::to_string(exitCode),
                  evidence);

              if (!handled &&
                  vix::cli::errors::RawLogDetectors::handleKnownRunFailure(runtimeLog, script))
              {
                handled = true;
              }
            }

            if (!handled)
            {
              info(label + " exited with code " +
                    std::to_string(exitCode) +
                    " (lifetime ~" + std::to_string(ms) + "ms).");
            }
          }

          for (;;)
          {
            std::this_thread::sleep_for(500ms);

            if (g_single_cpp_watch_interrupted)
              return 0;

            if (watched_inputs_changed())
            {
              accept_watched_change();
              rebuildRequested = true;
              break;
            }
          }

          break;
        }
      }
    }

    return 0;
#endif
  }

  int run_project_watch(const Options &opt, const std::filesystem::path &projectDir)
  {
#ifndef _WIN32

    using Clock = std::chrono::steady_clock;
    namespace fs = std::filesystem;

    const fs::path buildDir = projectDir / "build-dev";
    const std::string targetName = projectDir.filename().string();

    std::error_code ec;
    fs::create_directories(buildDir, ec);
    if (ec)
    {
      error("Unable to create dev build directory: " + buildDir.string() +
            " (" + ec.message() + ")");
      return 1;
    }

    auto compute_timestamp = [&](std::error_code &outEc) -> fs::file_time_type
    {
      using ftime = fs::file_time_type;
      outEc.clear();

      ftime latest = ftime::min();

      auto should_skip_dir = [](const fs::path &p) -> bool
      {
        const std::string name = p.filename().string();

        return name == ".git" ||
               name == ".vix" ||
               name == "build" ||
               name == "build-dev" ||
               name == "build-ninja" || name.rfind("build-ninja-", 0) == 0 ||
               name == "build-release" ||
               name == "node_modules" ||
               name == ".cache" ||
               name == ".idea" ||
               name == ".vscode";
      };

      auto should_watch_file = [](const fs::path &p) -> bool
      {
        const std::string name = p.filename().string();
        const std::string ext = p.extension().string();

        if (name == "CMakeLists.txt" ||
            name == "CMakePresets.json" ||
            name == "vix.toml" ||
            name == "vix.lock")
        {
          return true;
        }

        return ext == ".cpp" ||
               ext == ".cc" ||
               ext == ".cxx" ||
               ext == ".c" ||
               ext == ".hpp" ||
               ext == ".hh" ||
               ext == ".hxx" ||
               ext == ".h" ||
               ext == ".ipp" ||
               ext == ".cmake";
      };

      auto touch = [&](const fs::path &p)
      {
        std::error_code e;

        if (!fs::exists(p, e) || e)
          return;

        if (!fs::is_regular_file(p, e) || e)
          return;

        auto t = fs::last_write_time(p, e);
        if (!e && t > latest)
          latest = t;
      };

      for (auto it = fs::recursive_directory_iterator(
               projectDir,
               fs::directory_options::skip_permission_denied,
               outEc);
           !outEc && it != fs::recursive_directory_iterator();
           ++it)
      {
        const fs::path p = it->path();

        if (it->is_directory())
        {
          if (should_skip_dir(p))
            it.disable_recursion_pending();

          continue;
        }

        if (!it->is_regular_file())
          continue;

        if (!should_watch_file(p))
          continue;

        touch(p);
      }

      return latest;
    };

    std::error_code tsEc;
    auto lastStamp = compute_timestamp(tsEc);
    if (tsEc)
      do {
        vix::cli::diagnostics::Diagnostic finding;
        finding.severity = vix::cli::diagnostics::Severity::warning;
        finding.title = "Unable to compute initial timestamp for dev watch: " + tsEc.message();
        vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::runtime, std::cerr);
      } while (false);

    if (!opt.quiet)
    {
      vix::cli::style::message(std::cout, vix::cli::style::MessageKind::progress,
                               "Watching " + projectDir.string());
      vix::cli::style::message(std::cout, vix::cli::style::MessageKind::note,
                               "Target " + targetName);
      vix::cli::style::message(std::cout, vix::cli::style::MessageKind::help,
                               "Press Ctrl+C to stop");
    }

    while (true)
    {
      if (!has_cmake_cache(buildDir))
      {
        info("Configuring project for watch mode (build-dev/).");

        std::ostringstream oss;
        oss << "cd " << quote(buildDir.string()) << " && cmake ..";

        const std::string cmd = oss.str();

        const int code = run_cmd_live_filtered(cmd, "Configuring project");
        if (code != 0)
        {
          error("CMake configure failed for watch mode (build-dev/, code " + std::to_string(code) + ").", vix::cli::diagnostics::Category::runtime, std::cerr, {"Check your CMakeLists.txt or run the command manually:"});
          step("  cd " + buildDir.string());
          step("  cmake ..");

          return code != 0 ? code : 4;
        }

        if (!opt.quiet)
          vix::cli::util::ok_line(std::cout, "Configured");
      }

      {
        if (!opt.quiet)
        {
          std::cout << CYAN << BOLD << "Compiling " << RESET
                    << CYAN << BOLD << targetName << RESET
                    << GRAY << " (watch)" << RESET
                    << "\n";
        }

        watch_spinner_start("Building project...");

        std::ostringstream oss;

        oss << "cd " << quote(buildDir.string()) << " && cmake --build .";

        if (fs::exists(buildDir / "build.ninja"))
        {
          oss << " --";

          if (opt.jobs > 0)
            oss << " -j " << opt.jobs;

          oss << " --quiet";
        }
        else
        {
          if (opt.jobs > 0)
            oss << " -j " << opt.jobs;
        }

        const std::string cmd = oss.str();

        int code = 0;
        std::string buildLog = run_and_capture_with_code(cmd + " 2>&1", code);
        code = normalize_exit_code(code);

        if (code != 0)
        {
          watch_spinner_stop();

          if (!buildLog.empty())
          {
            (void)vix::cli::ErrorHandler::printBuildErrors(
                buildLog,
                buildDir,
                "Build failed in watch mode (build-dev/)");
          }
          else
          {
            error("Build failed in watch mode (build-dev/, code " + std::to_string(code) + ").");
          }

          do {
            vix::cli::diagnostics::Diagnostic finding;
            finding.severity = vix::cli::diagnostics::Severity::note;
            finding.title = "Fix the errors, save your files, and Vix will rebuild automatically.";
            vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::runtime, std::cerr);
          } while (false);

          while (true)
          {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));

            std::error_code loopEc;
            auto nowStamp = compute_timestamp(loopEc);
            if (!loopEc && nowStamp != lastStamp)
            {
              lastStamp = nowStamp;
              print_watch_restart_banner(projectDir, "Rebuilding project...");
              break;
            }
          }

          continue;
        }

        watch_spinner_finish();
      }

      auto exePathOpt = resolve_runnable_executable(buildDir);

      if (!exePathOpt)
      {
        const auto candidates = find_runnable_executables(buildDir, false);

        if (candidates.empty())
        {
          error("No runnable executable found.", vix::cli::diagnostics::Category::runtime, std::cerr, {"Resolved build directory: " + buildDir.string(), "The project may only build libraries, tests, or non-runnable targets."});
          return 1;
        }

        error("Multiple runnable executables found.", vix::cli::diagnostics::Category::runtime, std::cerr, {"Resolved build directory: " + buildDir.string(), "Run one explicitly:"});

        for (const auto &p : candidates)
          step("  vix run " + runnable_executable_display_path(p));

        return 1;
      }

      fs::path exePath = *exePathOpt;
      const auto childStart = Clock::now();

      ChildSetupPipe setup;
      if (!setup.valid()) { error("Unable to create child setup pipe"); return 1; }
      const std::string runCwd = opt.cwd.empty() ? projectDir.string() : normalize_cwd_if_needed(opt.cwd);
      const std::string exeStr = exePath.string();
      pid_t pid = ::fork();
      if (pid < 0)
      {
        error("Failed to fork() for dev process.");
        return 1;
      }

      if (pid == 0)
      {
        setup.child();
        if (::chdir(runCwd.c_str()) != 0) setup.fail(SetupStage::directory, errno);
        if (::setenv("VIX_STDOUT_MODE", "line", 1) != 0 || ::setenv("VIX_MODE", "dev", 1) != 0)
          setup.fail(SetupStage::environment, errno);
        ::execl(exeStr.c_str(), exeStr.c_str(), static_cast<char *>(nullptr));
        setup.fail(SetupStage::execute, errno);
      }
      setup.parent();
      bool setupFailed = false;

      watch_spinner_pause_for_output();
      if (dev_verbose_ui(opt))
        success("PID " + std::to_string(pid));

      bool needRestart = false;
      bool running = true;

      while (running)
      {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));

        std::error_code loopEc;
        auto nowStamp = compute_timestamp(loopEc);
        if (!loopEc && nowStamp != lastStamp)
        {
          lastStamp = nowStamp;
          print_watch_restart_banner(projectDir, "Rebuilding project...");
          needRestart = true;

          if (::kill(pid, SIGINT) != 0)
          {
          }
        }

        int status = 0;
        pid_t r = ::waitpid(pid, &status, WNOHANG);
        if (r == pid)
        {
          setupFailed = present_setup_failure(setup);
          running = false;

          const auto childEnd = Clock::now();
          const auto ms =
              std::chrono::duration_cast<std::chrono::milliseconds>(childEnd - childStart).count();

          int exitCode = 0;
          if (WIFEXITED(status))
            exitCode = WEXITSTATUS(status);
          else if (WIFSIGNALED(status))
            exitCode = 128 + WTERMSIG(status);

          if (!needRestart)
          {
            if (exitCode != 0 && !setupFailed)
            {
              info("Dev server exited with code " +
                    std::to_string(exitCode) +
                    " (lifetime ~" + std::to_string(ms) + "ms).");
            }
            else if (exitCode == 0)
            {
              success("Dev server stopped cleanly (lifetime ~" +
                      std::to_string(ms) + "ms).");
            }
            return exitCode;
          }
        }
      }
    }

    return 0;
#else
    (void)opt;
    (void)projectDir;
    error("run_project_watch is not implemented on Windows.");
    return 1;
#endif
  }

} // namespace vix::commands::RunCommand::detail
