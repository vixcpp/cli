#ifndef VIX_CLI_PLUGINS_MANAGED_HPP
#define VIX_CLI_PLUGINS_MANAGED_HPP
#include <optional>
#include <string>
#include <vector>
namespace vix::cli::plugins
{
  int manage(const std::vector<std::string> &arguments);
  int help();
  // A missing activation is not a diagnostic: preserve ordinary unknown-command handling.
  std::optional<int> dispatch(const std::string &name, const std::vector<std::string> &arguments);
  std::optional<int> installed_help(const std::string &name);
} // namespace vix::cli::plugins
#endif
