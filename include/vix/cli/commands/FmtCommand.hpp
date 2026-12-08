#ifndef VIX_CLI_COMMANDS_FMT_COMMAND_HPP
#define VIX_CLI_COMMANDS_FMT_COMMAND_HPP
#include <string>
#include <vector>
namespace vix::commands::FmtCommand
{
  int run(const std::vector<std::string> &args);
  int help();
} // namespace vix::commands::FmtCommand
#endif
