/** @file NewCommand.cpp
 * Canonical native-Vix project creation.
 */

#include <vix/cli/commands/NewCommand.hpp>
#include <vix/cli/commands/new/NewGenerator.hpp>

#include <filesystem>
#include <iostream>
#include <vix/cli/Style.hpp>
#include <vix/cli/util/Ui.hpp>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace gen = vix::commands::new_cmd::generator;

namespace vix::commands::NewCommand
{
  int run(const std::vector<std::string> &arguments)
  {
    if (arguments.size() != 1 || arguments.front().empty() || arguments.front().front() == '-')
    {
      vix::cli::style::error("Usage: vix new <path>", vix::cli::diagnostics::Category::arguments);
      return 2;
    }

    fs::path destination = arguments.front();
    if (!destination.is_absolute())
      destination = fs::current_path() / destination;
    // Creation traverses the original path without following symlinks, including before '..'.
    auto identityPath = destination.lexically_normal();
    if (identityPath.filename().empty())
      identityPath = identityPath.parent_path();
    const std::string projectName = identityPath.filename().string();
    std::string diagnostic;
    if (!gen::generate_native_project(destination, projectName, diagnostic))
    {
      vix::cli::style::error("Cannot create project: " + diagnostic);
      return 1;
    }
    if (!vix::cli::util::quiet_progress)
    {
      vix::cli::style::info("Created native C++ project " + projectName);
      vix::cli::style::info("Next: open the project directory and run vix run");
    }
    return 0;
  }

  int help()
  {
    std::cout
        << "Usage:\n  vix new <path>\n\n"
        << "Create a minimal native C++ project at the given path.\n\nArguments:\n  <path>  New or "
           "empty destination directory\n\nExamples:\n  vix new hello\n  vix new projects/hello\n";
    return 0;
  }
} // namespace vix::commands::NewCommand
