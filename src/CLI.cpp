/**
 *
 *  @file CLI.cpp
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

#include <vix/cli/CLI.hpp>
#if __has_include("vix_cli_version.hpp")
#include "vix_cli_version.hpp"
#endif
#include <vix/cli/plugins/Managed.hpp>
#include <vix/cli/diagnostics/Diagnostic.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>
#include <vix/cli/commands/Dispatch.hpp>
#include <vix/env/Legacy.hpp>
#include <vix/cli/Style.hpp>
#include <vix/log/Logger.hpp>
#include <vix/cli/util/Ui.hpp>

#include <iostream>
#include <unordered_map>
#include <vector>
#include <string>
#include <optional>
#include <cstdlib>
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <functional>
#include <utility>
#include <climits>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace vix
{
  using Logger = vix::log::Logger;
  using namespace vix::cli::style;

  namespace
  {
    namespace fs = std::filesystem;

    std::optional<fs::path> running_executable_path(const char *argumentZero)
    {
#ifdef _WIN32
      (void)argumentZero;
      std::wstring path(32768, L'\0');
      const DWORD length =
          GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
      if (length == 0 || length >= path.size())
        return std::nullopt;
      path.resize(length);
      return fs::path{path};
#else
      if (!argumentZero || !*argumentZero)
        return std::nullopt;
      const fs::path requested{argumentZero};
      std::error_code ec;
      if (requested.has_parent_path())
      {
        const auto resolved = fs::canonical(requested, ec);
        if (!ec && fs::is_regular_file(resolved, ec) && !ec)
          return resolved;
        return std::nullopt;
      }
      const char *pathValue = std::getenv("PATH");
      if (!pathValue)
        return std::nullopt;
      std::string_view paths{pathValue};
      std::size_t offset = 0;
      while (offset <= paths.size())
      {
        const auto end = paths.find(':', offset);
        const auto part = paths.substr(
            offset, end == std::string_view::npos ? std::string_view::npos : end - offset);
        const fs::path directory = part.empty() ? fs::path{"."} : fs::path{part};
        const auto candidate = directory / requested;
        ec.clear();
        if (fs::is_regular_file(candidate, ec) && !ec)
        {
          const auto resolved = fs::canonical(candidate, ec);
          if (!ec)
            return resolved;
        }
        if (end == std::string_view::npos)
          break;
        offset = end + 1;
      }
      return std::nullopt;
#endif
    }

    void expose_selected_installation_sdk(const char *argumentZero)
    {
      const auto executable = running_executable_path(argumentZero);
      if (!executable)
        return;
      const auto prefix = executable->parent_path().parent_path();
      std::error_code ec;
      if (!fs::is_regular_file(prefix / "lib" / "cmake" / "Vix" / "VixConfig.cmake", ec) || ec)
        return;
#ifdef _WIN32
      const DWORD oldSize = GetEnvironmentVariableW(L"CMAKE_PREFIX_PATH", nullptr, 0);
      std::wstring value;
      if (oldSize > 0)
      {
        value.resize(oldSize);
        const DWORD written = GetEnvironmentVariableW(L"CMAKE_PREFIX_PATH", value.data(), oldSize);
        if (written == 0 || written >= oldSize)
          value.clear();
        else
          value.resize(written);
      }
      const auto nativePrefix = prefix.native();
      const bool alreadyFirst =
          value == nativePrefix || (value.size() > nativePrefix.size() &&
                                    value.compare(0, nativePrefix.size(), nativePrefix) == 0 &&
                                    value[nativePrefix.size()] == L';');
      if (!alreadyFirst)
      {
        std::wstring combined = nativePrefix;
        if (!value.empty())
        {
          combined.push_back(L';');
          combined += value;
        }
        SetEnvironmentVariableW(L"CMAKE_PREFIX_PATH", combined.c_str());
      }
      SetEnvironmentVariableW(L"VIX_SELECTED_SDK_PREFIX", nativePrefix.c_str());
#else
      const std::string nativePrefix = prefix.string();
      const char *oldValue = std::getenv("CMAKE_PREFIX_PATH");
      const std::string oldPrefixes = oldValue ? oldValue : "";
      const bool alreadyFirst = oldPrefixes == nativePrefix ||
                                (oldPrefixes.size() > nativePrefix.size() &&
                                 oldPrefixes.compare(0, nativePrefix.size(), nativePrefix) == 0 &&
                                 oldPrefixes[nativePrefix.size()] == ':');
      if (!alreadyFirst)
      {
        const std::string combined =
            oldPrefixes.empty() ? nativePrefix : nativePrefix + ":" + oldPrefixes;
        setenv("CMAKE_PREFIX_PATH", combined.c_str(), 1);
      }
      setenv("VIX_SELECTED_SDK_PREFIX", nativePrefix.c_str(), 1);
#endif
    }

    std::string to_lower_copy(std::string s)
    {
      std::transform(s.begin(), s.end(), s.begin(),
                     [](unsigned char c)
                     { return static_cast<char>(std::tolower(c)); });
      return s;
    }

    std::optional<Logger::Level> parse_log_level(const std::string &raw)
    {
      const std::string s = to_lower_copy(raw);

      if (s == "trace")
        return Logger::Level::Trace;
      if (s == "debug")
        return Logger::Level::Debug;
      if (s == "info")
        return Logger::Level::Info;
      if (s == "warn" || s == "warning")
        return Logger::Level::Warn;
      if (s == "error" || s == "err")
        return Logger::Level::Error;
      if (s == "critical" || s == "fatal")
        return Logger::Level::Critical;

      return std::nullopt;
    }

    void present_argument_error(std::string message, std::vector<std::string> helps = {},
                                std::vector<std::string> notes = {})
    {
      vix::cli::diagnostics::Diagnostic diagnostic;
      diagnostic.identity = "arguments.unrecognized";
      diagnostic.origin = "CLI validation";
      diagnostic.basis = vix::cli::diagnostics::ClaimBasis::observed;
      diagnostic.title = std::move(message);
      diagnostic.helps = std::move(helps);
      diagnostic.notes = std::move(notes);
      vix::cli::diagnostics::present_diagnostic(
          diagnostic, vix::cli::diagnostics::Category::arguments, std::cerr);
    }

    static void print_invalid_log_level_error(
        const std::string &source, const std::string &value)
    {
      present_argument_error("Invalid log level",
          {"Expected: trace, debug, info, warn, error, critical",
           "Example: VIX_LOG_LEVEL=debug vix build --verbose"},
          {"source: " + source, "value: " + value});
    }

    static std::size_t levenshtein_distance(const std::string &a, const std::string &b)
    {
      const std::size_t m = a.size();
      const std::size_t n = b.size();

      std::vector<std::size_t> prev(n + 1), curr(n + 1);

      for (std::size_t j = 0; j <= n; ++j)
        prev[j] = j;

      for (std::size_t i = 1; i <= m; ++i)
      {
        curr[0] = i;
        for (std::size_t j = 1; j <= n; ++j)
        {
          const std::size_t cost = (a[i - 1] == b[j - 1]) ? 0u : 1u;

          curr[j] = std::min({prev[j] + 1u,
                              curr[j - 1] + 1u,
                              prev[j - 1] + cost});
        }
        prev = curr;
      }

      return prev[n];
    }

    static std::optional<std::string> find_closest_command(
        const std::string &input,
        const std::unordered_map<std::string, vix::cli::dispatch::Entry> &entries)
    {
      std::size_t bestScore = std::numeric_limits<std::size_t>::max();
      std::string best;

      for (const auto &[name, _] : entries)
      {
        const std::size_t d = levenshtein_distance(input, name);

        if (d < bestScore)
        {
          bestScore = d;
          best = name;
        }
      }

      if (bestScore <= 3)
        return best;

      return std::nullopt;
    }

    void apply_log_level_from_env(Logger &logger)
    {
      if (const char *env = vix::env::legacy::getenv("VIX_LOG_LEVEL"))
      {
        std::string value(env);

        if (auto lvl = parse_log_level(value))
        {
          logger.setLevel(*lvl);
        }
        else
        {
          print_invalid_log_level_error("VIX_LOG_LEVEL", value);
        }
      }
    }

  } // namespace

  CLI::CLI()
  {
  }

  int CLI::run(int argc, char **argv)
  {
#ifndef _WIN32
    setenv("VIX_CLI_PATH", argv[0], 1);
#else
    std::wstring executablePath(32768, L'\0');
    const DWORD pathLength = GetModuleFileNameW(nullptr, executablePath.data(),
                                                static_cast<DWORD>(executablePath.size()));
    if (pathLength > 0 && pathLength < executablePath.size())
    {
      executablePath.resize(pathLength);
      SetEnvironmentVariableW(L"VIX_CLI_PATH", executablePath.c_str());
    }
#endif
    expose_selected_installation_sdk(argc > 0 ? argv[0] : nullptr);

    auto &logger = Logger::getInstance();
    auto &dispatcher = vix::cli::dispatch::global();

    apply_log_level_from_env(logger);

    if (argc < 2)
      return help({});

    enum class VerbosityMode
    {
      Default,
      Verbose,
      Quiet
    };
    VerbosityMode verbosity = VerbosityMode::Default;
    bool globalHelp = false;
    bool globalVersion = false;
    bool globalVerbose = false;
    bool globalQuiet = false;
    int index = 1;

    while (index < argc)
    {
      std::string arg = argv[index];

      if (arg == "-h" || arg == "--help")
      {
        globalHelp = true;
        ++index;
        break;
      }

      if (arg == "-v" || arg == "--version")
      {
        globalVersion = true;
        ++index;
        break;
      }

      if (arg == "--verbose")
      {
        globalVerbose = true;
        verbosity = VerbosityMode::Verbose;
        ++index;
        continue;
      }

      if (arg == "--quiet" || arg == "-q")
      {
        globalQuiet = true;
        verbosity = VerbosityMode::Quiet;
        ++index;
        continue;
      }

      break;
    }

    if (globalVerbose && globalQuiet)
    {
      present_argument_error("--verbose and --quiet cannot be used together");
      return 2;
    }

    switch (verbosity)
    {
    case VerbosityMode::Verbose:
      logger.setLevel(Logger::Level::Debug);
      break;
    case VerbosityMode::Quiet:
      logger.setLevel(Logger::Level::Warn);
      break;
    default:
      break;
    }

    if (globalHelp)
      return help({});

    if (globalVersion)
      return version({});

    if (index >= argc)
      return help({});

    std::string cmd = argv[index];
    std::vector<std::string> args(argv + index + 1, argv + argc);

    // A supported source path uses the same implementation as `vix run`.
    // Built-in commands remain authoritative and plugin argv remains opaque.
    const bool directSource = std::filesystem::path{cmd}.extension() == ".cpp";
    const bool directRun = !dispatcher.has(cmd) && cmd != "help" && directSource;
    if (directRun)
    {
      args.insert(args.begin(), cmd);
      cmd = "run";
    }

    // Built-in command options may follow the command. Keep the tokens for
    // commands that already use them for command-specific presentation policy;
    // remove them for commands whose parsers accept only their own operands.
    if (dispatcher.has(cmd))
    {
      const bool commandHandlesVerbosity = cmd == "build" || cmd == "run" ||
        cmd == "dev" || cmd == "test" || cmd == "fmt";
      std::vector<std::string> commandArgs;
      commandArgs.reserve(args.size() + 1);
      // Prefix global options must reach command presentation policy just as
      // suffix options do. The invocation-wide scope alone only controls
      // generic activity messages, not command-specific warm/cold output.
      if (commandHandlesVerbosity && globalVerbose) commandArgs.emplace_back("--verbose");
      if (commandHandlesVerbosity && globalQuiet) commandArgs.emplace_back("--quiet");
      bool programArguments = false;
      for (const auto &arg : args)
      {
        if (arg == "--") programArguments = true;
        if (!programArguments && (arg == "--verbose" || arg == "--quiet" || arg == "-q"))
        {
          globalVerbose = globalVerbose || arg == "--verbose";
          globalQuiet = globalQuiet || arg != "--verbose";
          if (!commandHandlesVerbosity) continue;
        }
        commandArgs.push_back(arg);
      }
      args = std::move(commandArgs);
      if (globalVerbose && globalQuiet)
      {
        present_argument_error("--verbose and --quiet cannot be used together");
        return 2;
      }
      if (globalVerbose) logger.setLevel(Logger::Level::Debug);
      if (globalQuiet) logger.setLevel(Logger::Level::Warn);
    }

    // Plugin argv is opaque to Vix, including help, separators and verbosity.
    if (!directRun && !dispatcher.has(cmd) && cmd != "help")
    {
      const vix::cli::util::ProgressScope progress(globalQuiet, globalVerbose);
      if (auto status = vix::cli::plugins::dispatch(cmd, args))
        return *status;
    }

    bool oppositeCommandVerbosity = false;
    for (const auto &arg : args)
    {
      if (arg == "--") break;
      if ((globalVerbose && (arg == "--quiet" || arg == "-q")) ||
          (globalQuiet && arg == "--verbose"))
      {
        oppositeCommandVerbosity = true;
        break;
      }
    }
    if (oppositeCommandVerbosity)
    {
      present_argument_error("--verbose and --quiet cannot be used together");
      return 2;
    }

    if (cmd == "help")
      return help(args);

    if (!args.empty() && (args[0] == "--help" || args[0] == "-h"))
    {
      if (!dispatcher.has(cmd))
      {
        const auto suggestion = find_closest_command(cmd, dispatcher.entries());
        present_argument_error("unrecognized subcommand " + vix::cli::util::quote(cmd),
            suggestion ? std::vector<std::string>{"A similar command exists: " +
                vix::cli::util::quote(*suggestion)} : std::vector<std::string>{});

        return 1;
      }
      return dispatcher.help(cmd);
    }

    if (!dispatcher.has(cmd))
    {
      const auto suggestion = find_closest_command(cmd, dispatcher.entries());
      present_argument_error("unrecognized subcommand " + vix::cli::util::quote(cmd),
          suggestion ? std::vector<std::string>{"A similar command exists: " +
              vix::cli::util::quote(*suggestion)} : std::vector<std::string>{});

      return 1;
    }

    try
    {
      const vix::cli::util::ProgressScope progress(globalQuiet, globalVerbose);
      return dispatcher.run(cmd, args);
    }
    catch (const std::exception &ex)
    {
      vix::cli::diagnostics::Diagnostic diagnostic;
      diagnostic.identity = "runtime.unrecognized";
      diagnostic.origin = "CLI command execution";
      diagnostic.title = "Command failed: " + cmd;
      diagnostic.notes = {ex.what()};
      vix::cli::diagnostics::present_diagnostic(
          diagnostic, vix::cli::diagnostics::Category::runtime, std::cerr);
      return 1;
    }
  }

  int CLI::help(const std::vector<std::string> &args)
  {
    // Per-command help: vix help <command>
    if (!args.empty())
    {
      const std::string &cmd = args[0];

      if (vix::cli::dispatch::global().has(cmd))
        return vix::cli::dispatch::global().help(cmd);

      if (auto status = vix::cli::plugins::installed_help(cmd))
        return *status;

      present_argument_error(
          "unknown help topic " + vix::cli::util::quote(cmd));

      return 1;
    }

    std::ostream &out = std::cout;

    out << "Usage:\n";
    out << "  vix <command> [options]\n";
    out << "  vix <source.cpp> [options] [-- program-args...]\n";
    out << "  vix help <command>\n\n";

    out << "Project:\n";
    out << "  new <path>                 Create a minimal native Vix project\n";
    out << "  init                       Adopt the current directory as a Vix project\n";
    out << "  build                      Build the project\n";
    out << "  run                        Build and run the project\n";
    out << "  <source.cpp>               Build and run directly\n";
    out << "  test                       Run registered project tests\n";
    out << "  fmt                        Format C++ sources or check their layout\n";
    out << "  dev                        Run while watching for changes\n";
    out << "\n";

    out << "Packages:\n";
    out << "  add <package-or-url>       Add a package dependency\n";
    out << "  remove <package-or-url>    Remove a root package dependency\n";
    out << "  update                     Update all package dependencies\n";
    out << "  install                    Install locked package dependencies\n";
    out << "  publish                    Publish the current Registry package\n\n";

    out << "System:\n";
    out << "  plugin                     Manage installed executable plugins\n";
    out << "  upgrade                    Upgrade Vix (experimental)\n\n";

    out << "Global options:\n";
    out << "  --verbose                  Show additional details\n";
    out << "  -q, --quiet                Reduce command output\n";
    out << "  -h, --help                 Show command help\n";
    out << "  -v, --version              Show the installed version\n\n";

    out << "Use -- to separate program arguments from Vix options.\n";
    out << "Run 'vix help <command>' for detailed command usage.\n";
    out << "Documentation: "
        << link("https://vixcpp.com/docs")
        << "\n";

    return 0;
  }

  int CLI::version(const std::vector<std::string> &)
  {
#ifndef VIX_CLI_VERSION
#define VIX_CLI_VERSION "dev"
#endif
    std::cout << "vix " << VIX_CLI_VERSION << '\n';
    return 0;
  }

} // namespace vix
