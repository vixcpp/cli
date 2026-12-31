#include <vix/cli/commands/DevCommand.hpp>
#include <vix/cli/commands/RunCommand.hpp>
#include "AdvancedArgumentGroups.hpp"

#include <filesystem>
#include <iostream>
#include <vector>
#include <vix/cli/Style.hpp>

namespace vix::commands::DevCommand
{
  int run(const std::vector<std::string> &arguments)
  {
    const auto grouped = vix::commands::detail::normalize_advanced_argument_groups(arguments);
    if (!grouped.valid())
    {
      vix::cli::style::error(grouped.error, vix::cli::diagnostics::Category::arguments);
      return 2;
    }
    for (std::size_t index = 0; index < grouped.arguments.size(); ++index)
    {
      if (grouped.arguments[index] == "--")
        break;
      const auto &argument = grouped.arguments[index];
      // Run owns option validation. Only positional input can select source mode;
      // option payloads and the program tail must remain untouched.
      if (argument == "--dir" || argument == "-d" || argument == "--cwd" || argument == "--env" || argument == "--backend" ||
          argument == "--cmake" || argument == "--compiler-arg" || argument == "--linker-arg" ||
          argument == "-m" || argument == "-c" || argument == "-l")
      {
        if (index + 1 < grouped.arguments.size())
          ++index;
        continue;
      }
      if (!argument.empty() && argument.front() == '-')
        continue;
      const std::filesystem::path input{argument};
      if (input.extension() == ".cpp" || input.extension() == ".cc" || input.extension() == ".cxx")
      {
        vix::cli::style::error("vix dev accepts a project target, not a single source file.",
                               vix::cli::diagnostics::Category::arguments);
        return 2;
      }
    }
    return vix::commands::RunCommand::run_watched(grouped.arguments);
  }

  int help()
  {
    std::cout
        << "Usage:\n"
        << "  vix dev [target] [options] [-- program-args...]\n\n"
        << "For native Vix projects, build and restart a target as project files change.\n"
        << "External CMake projects currently run once; automatic watching is not available.\n\n"
        << "Options:\n"
        << "  -d, --dir <path>          Project directory\n"
        << "      --backend <native|cmake> Select the project build authority explicitly\n"
        << "  -r, --release             Build with release settings\n"
        << "  --cwd <path>              Runtime working directory\n"
        << "  --env <K=V>               Override a runtime variable (shell variables are inherited)\n"
        << "  --verbose                 Show additional output\n"
        << "  -q, --quiet               Reduce command output\n\n"
        << "  -h, --help                Show this help\n\n"
        << "Advanced:\n"
        << "  -m, --cmake <args...>    Configure arguments for external CMake projects\n"
        << "  Groups end at another group or Vix option; -- starts program arguments.\n\n"
        << "Diagnostics:\n"
        << "  Recommended diagnostics are enabled by default when Vix controls compilation.\n"
        << "  Automatic sanitizers are off on Windows; explicit modes require a GCC or Clang toolchain.\n"
        << "  --san                     ASan + UBSan\n"
        << "  --asan                    Detect memory-safety errors\n"
        << "  --ubsan                   Detect undefined behavior\n"
        << "  --tsan                    Detect data races\n"
        << "  --diagnostics=off         Disable automatic diagnostics\n\n"
        << "Examples:\n"
        << "  vix dev\n"
        << "  vix dev app\n"
        << "  vix dev app -- --port 8080\n";
    return 0;
  }
} // namespace vix::commands::DevCommand
