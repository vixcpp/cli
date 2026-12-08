/** @file InitCommand.cpp */
#include <vix/cli/commands/InitCommand.hpp>
#include <vix/cli/commands/new/NewGenerator.hpp>
#include <vix/cli/util/Ui.hpp>

#include <filesystem>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace vix::commands
{
  namespace fs = std::filesystem;

  int InitCommand::run(const std::vector<std::string> &args)
  {
    if (!args.empty())
    {
      if (args.size() == 1 && (args.front() == "--help" || args.front() == "-h"))
        return help();
      vix::cli::style::error(
          "vix init takes no arguments; it adopts the current directory without rearranging files.",
          vix::cli::diagnostics::Category::arguments);
      return 2;
    }

    std::error_code ec;
    const fs::path root = fs::current_path(ec);
    if (ec)
    {
      vix::cli::diagnostics::Diagnostic finding;
      finding.title = "Cannot determine the current directory";
      finding.origin = "filesystem";
      finding.domainCode = std::string(ec.category().name()) + ":" + std::to_string(ec.value());
      finding.notes.push_back(ec.message());
      vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::runtime,
                                                std::cerr);
      return 1;
    }

    std::string diagnostic;
    if (!new_cmd::generator::initialize_native_project(root, diagnostic))
    {
      vix::cli::style::error("Cannot initialize project: " + diagnostic,
                             vix::cli::diagnostics::Category::manifest);
      return 1;
    }
    if (!vix::cli::util::quiet_progress)
      vix::cli::style::info("Initialized native project: vix.toml");
    return 0;
  }

  int InitCommand::help()
  {
    std::cout << "Usage:\n  vix init\n\n"
              << "Adopt the current directory without moving or guessing files.\n";
    return 0;
  }
} // namespace vix::commands
