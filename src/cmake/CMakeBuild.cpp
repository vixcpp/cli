/**
 *
 *  @file CMakeBuild.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 */
#include <vix/cli/cmake/CMakeBuild.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <sstream>
#include <fstream>

#include <vix/cli/Style.hpp>
#include <vix/cli/util/Fs.hpp>
#include <vix/cli/util/Strings.hpp>

#include <vix/engine/Process.hpp>
#include <vix/engine/BuildParallelism.hpp>
#include <vix/env/Legacy.hpp>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#ifndef _WIN32
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#endif

#ifndef _WIN32
#include <cerrno>
#include <cstddef>

#ifndef _WIN32
#include <sys/ioctl.h>
#endif

namespace
{
  inline void write_all_fd(int fd, const char *data, std::size_t len) noexcept
  {
    while (len > 0)
    {
      const ssize_t w = ::write(fd, data, len);
      if (w > 0)
      {
        data += static_cast<std::size_t>(w);
        len -= static_cast<std::size_t>(w);
        continue;
      }

      if (w < 0 && errno == EINTR)
        continue;

      break;
    }
  }
} // namespace
#endif

namespace
{
  bool stdout_is_tty() noexcept
  {
#ifdef _WIN32
    return ::_isatty(::_fileno(stdout)) != 0;
#else
    return ::isatty(STDOUT_FILENO) != 0;
#endif
  }
} // namespace

#ifndef _WIN32
namespace
{
  std::size_t terminal_width() noexcept
  {
    struct winsize ws{};

    if (::ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0)
      return static_cast<std::size_t>(ws.ws_col);

    return 120;
  }

  std::string truncate_progress_text(const std::string &line, std::size_t maxWidth)
  {
    if (maxWidth == 0)
      return "";

    if (line.size() <= maxWidth)
      return line;

    if (maxWidth <= 3)
      return std::string(maxWidth, '.');

    const std::size_t keep = maxWidth - 3;
    return line.substr(0, keep) + "...";
  }

  std::string truncate_progress_action(const std::string &line, std::size_t maxWidth)
  {
    if (maxWidth == 0)
      return "";

    if (line.size() <= maxWidth)
      return line;

    if (maxWidth <= 3)
      return std::string(maxWidth, '.');

    // Ninja actions end with the object or source path, which is the useful part.
    return "..." + line.substr(line.size() - (maxWidth - 3));
  }

  std::string summarize_ninja_action(std::string_view action)
  {
    constexpr std::string_view cmakeFiles = "CMakeFiles/";
    const std::size_t cmakeFilesStart = action.find(cmakeFiles);
    if (cmakeFilesStart != std::string_view::npos)
    {
      const std::size_t sourceStart = action.find(
          ".dir/", cmakeFilesStart + cmakeFiles.size());
      if (sourceStart != std::string_view::npos)
      {
        const std::string_view source = action.substr(sourceStart + 5);
        constexpr std::string_view objectSuffixes[] = {".o", ".obj"};
        for (const std::string_view suffix : objectSuffixes)
        {
          if (source.size() > suffix.size() && source.ends_with(suffix))
            return std::string(source.substr(0, source.size() - suffix.size()));
        }
      }
    }

    constexpr std::string_view linking = "Linking ";
    if (action.rfind(linking, 0) == 0)
    {
      const std::string_view details = action.substr(linking.size());
      const std::size_t artifactStart = details.find_last_of(" \t");
      if (artifactStart != std::string_view::npos &&
          artifactStart + 1 < details.size() &&
          details.find_first_of(" \t") != artifactStart)
      {
        const std::string_view artifact = details.substr(artifactStart + 1);
        if (artifact.find_first_of(" \t") == std::string_view::npos)
          return std::string(artifact);
      }
    }

    return std::string(action);
  }

}
#endif

namespace vix::cli::build
{
  namespace util = vix::cli::util;
  namespace style = vix::cli::style;

  bool is_cmake_configure_summary_line(std::string_view line)
  {
    return (line.rfind("-- Configuring done", 0) == 0) ||
           (line.rfind("-- Generating done", 0) == 0) ||
           (line.find("Build files have been written to:") != std::string_view::npos);
  }

  bool is_configure_cmd(const std::vector<std::string> &argv)
  {
    bool hasS = false;
    bool hasB = false;

    for (const auto &a : argv)
    {
      if (a == "-S")
        hasS = true;
      if (a == "-B")
        hasB = true;
    }

    return !argv.empty() && argv[0] == "cmake" && hasS && hasB;
  }

  int default_jobs()
  {
    return vix::engine::default_build_jobs();
  }

  std::vector<std::string> cmake_configure_argv(
      const process::Plan &plan,
      const process::Options &opt,
      const std::optional<std::string> &projectPreset,
      bool projectGeneratorSpecified)
  {
    std::vector<std::string> argv;
    argv.reserve(32);

    const fs::path cmakeSourceDir =
        !plan.cmakeSourceDir.empty()
            ? plan.cmakeSourceDir
            : plan.projectDir;

    argv.push_back("cmake");
    argv.push_back(opt.cmakeVerbose ? "--log-level=VERBOSE" : "--log-level=WARNING");

    if (projectPreset)
    {
      argv.push_back("--preset");
      argv.push_back(*projectPreset);
    }

    argv.push_back("-S");
    argv.push_back(cmakeSourceDir.string());
    argv.push_back("-B");
    argv.push_back(plan.buildDir.string());
    if (!projectGeneratorSpecified)
    {
      argv.push_back("-G");
      argv.push_back(plan.preset.generator);
    }

    for (const auto &kv : plan.cmakeVars)
      argv.push_back("-D" + kv.first + "=" + kv.second);

    for (const auto &a : opt.cmakeArgs)
      argv.push_back(a);

    return argv;
  }

  std::vector<std::string> cmake_build_argv(
      const process::Plan &plan,
      const process::Options &opt)
  {
    std::vector<std::string> argv;
    argv.reserve(18);

    argv.push_back("cmake");
    argv.push_back("--build");
    argv.push_back(plan.buildDir.string());
    argv.push_back("--config");
    argv.push_back(plan.preset.buildType);

    int jobs = opt.jobs;
    if (jobs <= 0)
      jobs = default_jobs();

    if (!opt.buildTarget.empty() && opt.buildTarget != "all")
    {
      argv.push_back("--target");
      argv.push_back(opt.buildTarget);
    }

    argv.push_back("--");
    argv.push_back("-j");
    argv.push_back(std::to_string(jobs));

    return argv;
  }

  std::vector<std::string> ninja_dry_run_argv(
      const process::Plan &plan,
      const process::Options &opt)
  {
    (void)opt;
    return {"ninja", "-C", plan.buildDir.string(), "-n"};
  }

  std::vector<std::pair<std::string, std::string>>
  ninja_env(const process::Options &opt, const process::Plan &plan)
  {
    std::vector<std::pair<std::string, std::string>> env;

    if (!opt.status)
      return env;

    if (plan.preset.generator == "Ninja" && stdout_is_tty())
      env.emplace_back("NINJA_STATUS", "[%f/%t] ");

    return env;
  }

#ifndef _WIN32

  process::ExecResult run_process_capture(
      const std::vector<std::string> &argv,
      const std::vector<std::pair<std::string, std::string>> &extraEnv,
      std::string &outText)
  {
    vix::engine::process::Command command;
    command.argv = argv;
    command.environment = extraEnv;
    command.mergeStdErr = true;

    vix::engine::process::ObservationOptions options;
    options.retainedBytes = 1024 * 1024;
    const auto processResult = vix::engine::process::observe(command, options);

    outText = processResult.stdoutEvidence;
    if (!processResult.errorMessage.empty())
      outText += processResult.errorMessage + "\n";

    process::ExecResult r;
    r.exitCode = processResult.exitCode;
    r.displayCommand = util::join_display_cmd(argv);
    r.captureComplete = processResult.captureComplete && processResult.evidenceComplete;
    if (!r.captureComplete)
      style::error("Backend diagnostic capture is incomplete", diagnostics::Category::build);
    r.producedOutput = !outText.empty();

    const auto newline = outText.find('\n');
    r.capturedFirstLine =
        util::trim(newline == std::string::npos ? outText : outText.substr(0, newline));

    return r;
  }

  process::ExecResult run_process_live_to_log(
      const std::vector<std::string> &argv,
      const std::vector<std::pair<std::string, std::string>> &extraEnv,
      const fs::path &logPath,
      bool quiet,
      bool cmakeVerbose,
      bool progressOnly,
      BuildOutputObserver outputObserver,
      std::optional<bool> heartbeat)
  {
    process::ExecResult r;
    r.displayCommand = util::join_display_cmd(argv);

    const bool interactiveOutput = stdout_is_tty();

    const bool filterCMakeSummary = is_configure_cmd(argv) && !cmakeVerbose;

    const bool isConfigure = is_configure_cmd(argv);

    const bool heartbeatEnabled = [&]() -> bool
    {
      if (quiet || !interactiveOutput)
        return false;

      if (heartbeat.has_value())
        return *heartbeat;

      /*
       * Configure can stay silent for a long time when CMake FetchContent
       * downloads dependencies. Keep a heartbeat enabled by default for
       * configure, while still allowing explicit control through the env var.
       */
      const char *v = vix::env::legacy::getenv("VIX_BUILD_HEARTBEAT");
      if (!v || !*v)
        return isConfigure;

      std::string s(v);
      s = util::trim(s);
      for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

      if (s == "0" || s == "false" || s == "no" || s == "off")
        return false;

      return (s == "1" || s == "true" || s == "yes" || s == "on");
    }();

    // The ordinary non-interactive backend route only needs an owned process,
    // a complete build log, and an optional observer. Engine owns its process
    // group and interruption here. The legacy branch below still serves the
    // interactive progress renderer until that renderer is retired.
    if (quiet && !progressOnly && !cmakeVerbose)
    {
      std::ofstream log(logPath, std::ios::binary | std::ios::trunc);
      if (!log)
      {
        r.exitCode = 127;
        r.captureComplete = false;
        return r;
      }

      struct Forwarder
      {
        std::ofstream &log;
        BuildOutputObserver &observer;
        std::string firstLine;
        bool gotFirstLine{false};
        bool failed{false};

        static bool write(void *opaque,
                          vix::engine::process::OutputStream,
                          std::string_view bytes) noexcept
        {
          auto &self = *static_cast<Forwarder *>(opaque);
          try
          {
            self.log.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
            if (!self.log)
              self.failed = true;
            if (self.observer)
              self.observer(bytes);
            if (!self.gotFirstLine)
            {
              const std::size_t end = bytes.find('\n');
              const std::size_t remaining =
                  self.firstLine.size() < 4096 ? 4096 - self.firstLine.size() : 0;
              self.firstLine.append(bytes.substr(0, std::min(end, remaining)));
              self.gotFirstLine = end != std::string_view::npos;
            }
          }
          catch (...)
          {
            self.failed = true;
          }
          return !self.failed;
        }
      } forwarder{log, outputObserver, {}, false, false};

      vix::engine::process::Command command;
      command.argv = argv;
      command.environment = extraEnv;
      if (!interactiveOutput)
      {
        // The previous POSIX child cleared a caller's interactive Ninja
        // status format. Engine's environment contract has set overrides;
        // select Ninja's ordinary line-oriented status explicitly.
        command.environment.emplace_back("NINJA_STATUS", "[%f/%t] ");
      }
      command.mergeStdErr = true;
      vix::engine::process::ObservationOptions options;
      options.retainedBytes = 1024 * 1024;
      options.sink = {&forwarder, &Forwarder::write};
      options.ownProcessGroup = true;
      options.forwardInterrupts = true;
      const auto observed = vix::engine::process::observe(command, options);
      log.flush();
      r.exitCode = observed.exitCode;
      r.interrupted = observed.interrupted;
      r.producedOutput = observed.stdoutBytes + observed.stderrBytes > 0;
      // Retained in-memory evidence is bounded, but the sink has the complete
      // backend log. Its bounded prefix is not the authoritative capture.
      r.captureComplete = observed.captureComplete &&
                          !observed.sinkClosed &&
                          !forwarder.failed && log.good();
      r.capturedFirstLine = util::trim(forwarder.firstLine);
      if (!observed.errorMessage.empty())
        r.capturedFirstLine = observed.errorMessage;
      return r;
    }

    int pipefd[2];
    if (::pipe(pipefd) != 0)
    {
      r.exitCode = 127;
      return r;
    }

    int logfd = ::open(logPath.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (logfd < 0)
    {
      ::close(pipefd[0]);
      ::close(pipefd[1]);
      r.exitCode = 127;
      return r;
    }

    pid_t pid = ::fork();
    if (pid == 0)
    {
      ::dup2(pipefd[1], STDOUT_FILENO);
      ::dup2(pipefd[1], STDERR_FILENO);

      ::close(pipefd[0]);
      ::close(pipefd[1]);

      // The child inherits the parent's environment.  Omitting an override
      // from ninja_env() therefore does not remove a caller-provided status
      // format, whose progress renderer uses carriage returns.
      if (!interactiveOutput)
        ::unsetenv("NINJA_STATUS");

      for (const auto &kv : extraEnv)
        ::setenv(kv.first.c_str(), kv.second.c_str(), 1);

      std::vector<char *> cargv;
      cargv.reserve(argv.size() + 1);
      for (const auto &s : argv)
        cargv.push_back(const_cast<char *>(s.c_str()));
      cargv.push_back(nullptr);

      ::execvp(cargv[0], cargv.data());
      _exit(127);
    }

    ::close(pipefd[1]);

    std::string firstLine;
    bool gotFirstLine = false;

    std::string consoleBuf;
    consoleBuf.reserve(8192);
    bool fragmentedConsoleLine = false;

    std::string currentProgressLine;
    bool progressVisible = false;
    bool heartbeatVisible = false;
    std::string lastRenderedProgressLine;
    auto lastProgressRenderTs = std::chrono::steady_clock::now();

    auto is_progress_line = [](const std::string &line) -> bool
    {
      if (line.empty())
        return false;
      if (line[0] != '[')
        return false;

      const auto rb = line.find(']');
      if (rb == std::string::npos)
        return false;

      const auto slash = line.find('/', 1);
      if (slash == std::string::npos || slash > rb)
        return false;

      return true;
    };

    auto should_skip_progress_line = [](const std::string &line) -> bool
    {
      return line.find("Copy compile_commands.json to project root") != std::string::npos ||
             line.find("Re-checking globbed directories") != std::string::npos;
    };

    auto clear_progress_line = [&]() -> void
    {
      if (quiet || !progressVisible)
        return;

      constexpr const char *clear = "\r\033[2K\033[1A\r\033[2K";
      write_all_fd(STDOUT_FILENO, clear, std::strlen(clear));

      progressVisible = false;
    };

    auto clear_rendered_progress_lines = [&]() -> void
    {
      if (quiet || !progressVisible)
        return;

      // Frames are always two non-wrapping physical lines. Clear the action
      // first, then move up to clear the progress line.
      constexpr const char *clear = "\r\033[2K\033[1A\r\033[2K";
      write_all_fd(STDOUT_FILENO, clear, std::strlen(clear));
    };

    auto render_progress_line = [&](const std::string &line) -> void
    {
      if (quiet || line.empty())
        return;

      const auto now = std::chrono::steady_clock::now();
      const auto elapsedMs =
          std::chrono::duration_cast<std::chrono::milliseconds>(
              now - lastProgressRenderTs)
              .count();

      if (line == lastRenderedProgressLine && progressVisible)
        return;

      if (progressVisible && elapsedMs < 120)
        return;

      lastProgressRenderTs = now;
      lastRenderedProgressLine = line;

      std::size_t slash = line.find('/');
      std::size_t rb = line.find(']');

      int current = 0;
      int total = 1;
      std::string action;

      if (line[0] == '[' &&
          slash != std::string::npos &&
          rb != std::string::npos &&
          slash < rb)
      {
        try
        {
          current = std::stoi(line.substr(1, slash - 1));
          total = std::stoi(line.substr(slash + 1, rb - slash - 1));
          const std::size_t actionStart = line.find_first_not_of(" \t", rb + 1);
          action = actionStart == std::string::npos ? "" : line.substr(actionStart);
        }
        catch (...)
        {
          current = 0;
          total = 1;
          action = line;
        }
      }

      const std::size_t width = terminal_width();

      int barWidth = 28;

      if (width < 90)
        barWidth = 18;

      if (width < 60)
        barWidth = 10;

      if (width < 45)
        barWidth = 0;

      const int percent =
          total > 0
              ? std::clamp(
                    static_cast<int>(
                        (static_cast<double>(current) / static_cast<double>(total)) *
                        100.0),
                    0,
                    100)
              : 0;
      const std::string progress =
          std::to_string(percent) + "%";
      const std::size_t fixedWidth =
          2 + std::string("build ").size() + progress.size();
      const std::size_t availableBarWidth =
          width > fixedWidth + 3 ? width - fixedWidth - 3 : 0;
      barWidth = std::min(
          barWidth,
          static_cast<int>(availableBarWidth));

      const int filled =
          total > 0 && barWidth > 0
              ? std::clamp(
                    static_cast<int>(
                        (static_cast<double>(current) / static_cast<double>(total)) *
                        static_cast<double>(barWidth)),
                    0,
                    barWidth)
              : 0;

      std::string bar;

      if (barWidth > 0)
      {
        bar += style::ACCENT;
        for (int i = 0; i < filled; ++i)
          bar += "█";
        bar += style::MUTED;
        for (int i = filled; i < barWidth; ++i)
          bar += "░";
        bar += style::RESET;
      }

      std::ostringstream lineOut;
      lineOut << "  " << style::ACCENT << "build " << style::RESET;

      if (!bar.empty())
        lineOut << bar << "    ";

      lineOut << style::ACCENT << progress << style::RESET;

      const std::size_t actionWidth = width > 4 ? width - 4 : 0;
      const std::string visibleAction =
          truncate_progress_action(
              summarize_ninja_action(action),
              actionWidth);

      std::ostringstream actionOut;
      actionOut << "  " << style::MUTED << "› " << style::RESET
                << visibleAction;

      if (progressVisible)
        clear_rendered_progress_lines();

      const std::string rendered =
          "\r\033[2K" + lineOut.str() + "\n\r\033[2K" + actionOut.str();
      write_all_fd(STDOUT_FILENO, rendered.data(), rendered.size());

      progressVisible = true;
      heartbeatVisible = false;
    };

    auto keep_progress_line = [&]() -> void
    {
      if (quiet || !progressVisible)
        return;

      const std::size_t width = terminal_width();

      int barWidth = 28;

      if (width < 90)
        barWidth = 18;

      if (width < 60)
        barWidth = 10;

      if (width < 45)
        barWidth = 0;

      clear_rendered_progress_lines();

      std::string out;
      out += "  ";
      out += style::ACCENT;
      out += "build ";
      if (barWidth > 0)
      {
        for (int i = 0; i < barWidth; ++i)
          out += "█";
        out += "    ";
      }

      out += "done";
      out += style::RESET;
      out += "\n";

      write_all_fd(STDOUT_FILENO, out.data(), out.size());

      progressVisible = false;
      currentProgressLine.clear();
      lastRenderedProgressLine.clear();
    };

    auto clear_progress_line_for_error = [&]() -> void
    {
      if (quiet || !progressVisible)
        return;

      clear_rendered_progress_lines();

      progressVisible = false;
      currentProgressLine.clear();
      lastRenderedProgressLine.clear();
    };

    auto finish_heartbeat_line = [&]() -> void
    {
      if (quiet || !heartbeatVisible)
        return;

      constexpr const char *clear = "\r\033[2K";
      write_all_fd(STDOUT_FILENO, clear, std::strlen(clear));

      heartbeatVisible = false;
    };

    auto should_echo_line = [&](const std::string &line) -> bool
    {
      if (quiet)
        return false;

      if (filterCMakeSummary)
        return false;

      if (!progressOnly)
        return true;

      if (line == "ninja: build stopped: subcommand failed.")
        return false;

      if (line == "ninja: no work to do.")
        return false;

      if (line.find("Re-running CMake...") != std::string::npos)
        return false;

      if (line.find("Copy compile_commands.json to project root") != std::string::npos)
        return false;

      /*
       * In progress-only mode, keep raw compiler/linker errors out of the live
       * console. They are already written to build.log and will be rendered by
       * ErrorHandler with the unified Vix diagnostic style after the process exits.
       */
      return false;
    };

    std::string buf(16 * 1024, '\0');

    const auto startTs = std::chrono::steady_clock::now();
    auto lastOutputTs = startTs;
    auto lastHeartbeatTs = startTs;
    bool heartbeatPrinted = false;

    while (true)
    {
      struct pollfd pfd;
      pfd.fd = pipefd[0];
      pfd.events = POLLIN | POLLHUP | POLLERR;
      pfd.revents = 0;

      const int pr = ::poll(&pfd, 1, 250);

      if (pr < 0)
      {
        if (errno == EINTR)
          continue;
        break;
      }

      if (pr > 0 && (pfd.revents & POLLIN))
      {
        const ssize_t n = ::read(pipefd[0], &buf[0], buf.size());
        if (n <= 0)
          break;

        r.producedOutput = true;
        lastOutputTs = std::chrono::steady_clock::now();

        write_all_fd(
            logfd,
            buf.data(),
            static_cast<std::size_t>(n));

        if (outputObserver)
        {
          outputObserver(
              std::string_view(
                  buf.data(),
                  static_cast<std::size_t>(n)));
        }

        if (!gotFirstLine)
        {
          for (ssize_t i = 0; i < n; ++i)
          {
            const char c = buf[static_cast<std::size_t>(i)];
            if (c == '\n')
            {
              gotFirstLine = true;
              break;
            }
            if (firstLine.size() < 200)
              firstLine.push_back(c);
          }
        }

        if (!quiet)
        {
          if (interactiveOutput)
          {
            consoleBuf.append(buf.data(), static_cast<std::size_t>(n));
          }
          else
          {
            for (ssize_t i = 0; i < n; ++i)
            {
              const char c = buf[static_cast<std::size_t>(i)];
              if (c == '\r')
              {
                if (i + 1 < n && buf[static_cast<std::size_t>(i + 1)] == '\n')
                  continue;
                consoleBuf.push_back('\n');
              }
              else
              {
                consoleBuf.push_back(c);
              }
            }
          }

          std::size_t start = 0;
          while (true)
          {
            const std::size_t nl = consoleBuf.find('\n', start);
            if (nl == std::string::npos)
              break;

            std::string line = consoleBuf.substr(start, nl - start);

            if (fragmentedConsoleLine)
            {
              line.push_back('\n');
              write_all_fd(STDOUT_FILENO, line.data(), line.size());
              fragmentedConsoleLine = false;
            }
            else if (progressOnly && is_progress_line(line))
            {
              if (!should_skip_progress_line(line))
              {
                currentProgressLine = line;
                render_progress_line(currentProgressLine);
              }
            }
            else if (should_echo_line(line))
            {
              // Only a rendered heartbeat owns a transient terminal line.
              // Ordinary child output must not mark one as visible, otherwise
              // the unconditional completion cleanup emits a stray CR outside
              // an interactive terminal.
              finish_heartbeat_line();
              line.push_back('\n');
              write_all_fd(STDOUT_FILENO, line.data(), line.size());
            }

            start = nl + 1;
          }

          if (start > 0)
            consoleBuf.erase(0, start);
          // Do not retain an unbounded newline-free backend line. Once a
          // line exceeds this window, forward it literally; fragments are
          // not independently interpreted as progress messages.
          if (consoleBuf.size() >= 64 * 1024)
          {
            finish_heartbeat_line();
            write_all_fd(STDOUT_FILENO, consoleBuf.data(), consoleBuf.size());
            consoleBuf.clear();
            fragmentedConsoleLine = true;
          }
        }

        continue;
      }

      if (pr > 0 && (pfd.revents & (POLLHUP | POLLERR)))
        break;

      if (heartbeatEnabled)
      {
        const auto now = std::chrono::steady_clock::now();
        const auto silenceMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - lastOutputTs).count();
        const auto hbMs =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - lastHeartbeatTs).count();

        if (silenceMs >= 5000 && hbMs >= 5000)
        {
          lastHeartbeatTs = now;
          const auto elapsedMs =
              std::chrono::duration_cast<std::chrono::milliseconds>(now - startTs).count();

          if (progressVisible)
            clear_progress_line();

          std::string msg;

          if (isConfigure)
          {
            msg =
                "  " +
                std::string(style::CYAN) +
                "configure" +
                style::RESET +
                " still running... " +
                style::GRAY +
                "(" + util::format_seconds(elapsedMs) + ", checking/downloading dependencies)" +
                style::RESET;
          }
          else
          {
            msg =
                "  " +
                std::string(style::CYAN) +
                "build" +
                style::RESET +
                " still running... " +
                style::GRAY +
                "(" + util::format_seconds(elapsedMs) + ")" +
                style::RESET;
          }

          const std::size_t width = terminal_width();

          std::string line;
          line += "\r";
          line.append(width, ' ');
          line += "\r";
          line += truncate_progress_text(msg, width);

          write_all_fd(STDOUT_FILENO, line.data(), line.size());
          heartbeatVisible = true;

          if (!currentProgressLine.empty())
            render_progress_line(currentProgressLine);

          heartbeatPrinted = true;
        }
      }
    }

    if (!quiet && !consoleBuf.empty())
    {
      if (fragmentedConsoleLine)
      {
        write_all_fd(STDOUT_FILENO, consoleBuf.data(), consoleBuf.size());
      }
      else if (progressOnly && is_progress_line(consoleBuf))
      {
        if (!should_skip_progress_line(consoleBuf))
        {
          currentProgressLine = consoleBuf;
          render_progress_line(currentProgressLine);
        }
      }
      else if (should_echo_line(consoleBuf))
      {
        std::string tail = consoleBuf + "\n";
        write_all_fd(STDOUT_FILENO, tail.data(), tail.size());
      }
    }

    ::close(pipefd[0]);
    ::close(logfd);

    int status = 0;
    if (::waitpid(pid, &status, 0) < 0)
    {
      if (!quiet && progressVisible)
        clear_progress_line_for_error();

      r.exitCode = 127;
      return r;
    }

    r.exitCode = process::normalize_exit_code(status);

    if (!quiet && progressVisible)
    {
      if (r.exitCode == 0)
        keep_progress_line();
      else
        clear_progress_line_for_error();
    }

    if (heartbeatEnabled && heartbeatPrinted)
    {
      finish_heartbeat_line();
    }

    r.capturedFirstLine = util::trim(firstLine);
    finish_heartbeat_line();
    return r;
  }

#else // _WIN32

  process::ExecResult run_process_capture(
      const std::vector<std::string> &argv,
      const std::vector<std::pair<std::string, std::string>> &extraEnv,
      std::string &outText)
  {
    vix::engine::process::Command command;
    command.argv = argv;
    command.environment = extraEnv;
    command.mergeStdErr = true;

    vix::engine::process::ObservationOptions options;
    options.retainedBytes = 1024 * 1024;
    const auto processResult = vix::engine::process::observe(command, options);

    outText = processResult.stdoutEvidence;
    if (!processResult.errorMessage.empty())
      outText += processResult.errorMessage + "\n";

    process::ExecResult r;
    r.exitCode = processResult.exitCode;
    r.displayCommand = util::join_display_cmd(argv);
    r.captureComplete = processResult.captureComplete && processResult.evidenceComplete;
    if (!r.captureComplete)
      style::error("Backend diagnostic capture is incomplete", diagnostics::Category::build);
    r.producedOutput = !outText.empty();

    const auto newline = outText.find('\n');
    r.capturedFirstLine =
        util::trim(newline == std::string::npos ? outText : outText.substr(0, newline));

    return r;
  }

  process::ExecResult run_process_live_to_log(
      const std::vector<std::string> &argv,
      const std::vector<std::pair<std::string, std::string>> &extraEnv,
      const fs::path &logPath,
      bool quiet,
      bool cmakeVerbose,
      bool progressOnly,
      BuildOutputObserver outputObserver,
      std::optional<bool> heartbeat)
  {
    process::ExecResult r;
    r.displayCommand = util::join_display_cmd(argv);

    (void)cmakeVerbose;
    (void)progressOnly;
    (void)heartbeat;

    // Reuse Engine pipe ownership. Do not mutate the parent environment or
    // read/replay an arbitrarily large log after process completion.
    std::ofstream log(logPath, std::ios::binary | std::ios::trunc);
    if (!log)
    {
      style::error("Unable to open backend log: " + logPath.string(), diagnostics::Category::build);
      r.exitCode = 1;
      return r;
    }
    struct Forwarder
    {
      std::ofstream &log;
      BuildOutputObserver &observer;
      bool quiet;
      bool failed{false};
      static bool write(void *opaque, vix::engine::process::OutputStream,
                        std::string_view bytes) noexcept
      {
        auto &self = *static_cast<Forwarder *>(opaque);
        try
        {
          self.log.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
          if (!self.log) self.failed = true;
          if (self.observer) self.observer(bytes);
          if (!self.quiet) std::cerr.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
          if (!self.quiet && !std::cerr) self.failed = true;
        }
        catch (...) { self.failed = true; }
        // Continue draining even after a failed log/sink, preserving process
        // status and preventing a child pipe deadlock.
        return !self.failed;
      }
    } forwarder{log, outputObserver, quiet};
    vix::engine::process::Command command;
    command.argv = argv;
    command.environment = extraEnv;
    command.mergeStdErr = true; // build observer's existing merged contract
    vix::engine::process::ObservationOptions options;
    options.retainedBytes = 4096; // only the first-line summary is needed here
    options.sink = {&forwarder, Forwarder::write};
    const auto observed = vix::engine::process::observe(command, options);
    log.flush();
    r.exitCode = observed.exitCode;
    r.producedOutput = observed.stdoutBytes != 0 || observed.stderrBytes != 0;
    const auto newline = observed.stdoutEvidence.find('\n');
    r.capturedFirstLine = util::trim(observed.stdoutEvidence.substr(0, newline));
    r.captureComplete = observed.captureComplete && !forwarder.failed && bool(log);
    if (!observed.started || !r.captureComplete)
    {
      diagnostics::Diagnostic finding;
      finding.title = !observed.started ? "Unable to start backend process" : "Backend output capture is incomplete";
      finding.origin = "Engine process observation";
      if (!observed.errorMessage.empty()) finding.notes.push_back(observed.errorMessage);
      finding.notes.push_back("Backend log: " + logPath.string());
      diagnostics::present_diagnostic(finding, diagnostics::Category::build, std::cerr);
    }

    return r;
  }

#endif // _WIN32

  bool ninja_is_up_to_date(const process::Options &opt, const process::Plan &plan)
  {
    if (!opt.dryUpToDate)
      return false;
    if (plan.preset.generator != "Ninja")
      return false;

    std::string out;
    const process::ExecResult r = run_process_capture(
        ninja_dry_run_argv(plan, opt),
        ninja_env(opt, plan),
        out);

    if (r.exitCode != 0 || !r.captureComplete)
      return false;

    out = util::trim(out);
    return out.empty() || out == "ninja: no work to do.";
  }

  void print_preset_summary(const process::Options &opt, const process::Plan &plan)
  {
    if (opt.quiet)
      return;

    if (plan.launcher)
      style::step(std::string("compiler cache: ") + *plan.launcher);
    if (plan.fastLinkerFlag)
      style::step(std::string("fast linker: ") + *plan.fastLinkerFlag);

    for (const auto &kv : plan.cmakeVars)
      style::step(kv.first + "=" + kv.second);

    std::cout << "\n";
  }

} // namespace vix::cli::build
