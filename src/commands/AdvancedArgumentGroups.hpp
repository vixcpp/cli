#ifndef VIX_CLI_COMMANDS_ADVANCED_ARGUMENT_GROUPS_HPP
#define VIX_CLI_COMMANDS_ADVANCED_ARGUMENT_GROUPS_HPP

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace vix::commands::detail
{
  struct AdvancedArgumentGroupsResult
  {
    std::vector<std::string> arguments;
    std::string error;
    [[nodiscard]] bool valid() const noexcept { return error.empty(); }
  };

  // Groups end at another forwarding group, a recognized Vix option, or --.
  // Attached forms remain one literal argument and can carry Vix option names.
  [[nodiscard]] inline bool advanced_group_boundary(std::string_view value)
  {
    constexpr std::string_view options[] = {
      "-m", "--cmake", "-c", "--compiler", "-l", "--linker",
      "--compiler-arg", "--linker-arg", "--", "-h", "--help", "-q", "--quiet",
      "--verbose", "-r", "--release", "-d", "--dir", "--cwd", "--env",
      "-j", "--jobs", "-p", "--platform", "--target", "--preset", "-o", "--out",
      "--clean", "--san", "--asan", "--ubsan", "--tsan", "--diagnostics",
      "--watch", "--check", "--list", "--cmake-verbose", "--linker",
      "--launcher", "--sysroot", "--static", "--fast", "--no-cache",
      "--linker-mode", "-e", "--emit", "--backend",
      "--explain", "--targets", "--bin", "--compiler-fingerprint"
    };
    return std::any_of(std::begin(options), std::end(options), [&](std::string_view option)
      { return value == option || (value.size() > option.size() &&
          value.starts_with(option) && value[option.size()] == '='); });
  }

  [[nodiscard]] inline AdvancedArgumentGroupsResult normalize_advanced_argument_groups(
    const std::vector<std::string> &arguments)
  {
    AdvancedArgumentGroupsResult result;
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
      const auto &token = arguments[index];
      if (token == "--")
      {
        result.arguments.insert(result.arguments.end(), arguments.begin() +
          static_cast<std::ptrdiff_t>(index), arguments.end());
        break;
      }
      if (token == "--compiler-arg" || token == "--linker-arg")
      {
        result.arguments.push_back(token);
        if (index + 1 < arguments.size()) result.arguments.push_back(arguments[++index]);
        continue;
      }
      const std::string_view group = token == "-m" || token == "--cmake" ? "--cmake" :
        token == "-c" || token == "--compiler" ? "--compiler-arg" :
        token == "-l" || token == "--linker" ? "--linker-arg" : "";
      if (!group.empty())
      {
        std::size_t count = 0;
        while (index + 1 < arguments.size() &&
               !advanced_group_boundary(arguments[index + 1]))
        {
          result.arguments.push_back(std::string{group} + "=" + arguments[++index]);
          ++count;
        }
        if (!count)
        {
          result.error = "Missing argument after " + token;
          return result;
        }
        continue;
      }
      const auto attached = [&](std::string_view prefix, std::string_view normalized)
      {
        if (!token.starts_with(prefix)) return false;
        result.arguments.push_back(std::string{normalized} + token.substr(prefix.size()));
        return true;
      };
      if (attached("-m=", "--cmake=") || attached("-c=", "--compiler-arg=") ||
          attached("-l=", "--linker-arg=") || attached("--compiler=", "--compiler-arg=") ||
          attached("--linker=", "--linker-arg="))
        continue;
      result.arguments.push_back(token);
    }
    return result;
  }

  [[nodiscard]] inline bool has_native_emission_request(const std::vector<std::string> &arguments)
  {
    const auto grouped = normalize_advanced_argument_groups(arguments);
    if (!grouped.valid()) return false; // The owning command reports the parse error.
    for (std::size_t index = 0; index < grouped.arguments.size(); ++index)
    {
      const auto &value = grouped.arguments[index];
      if (value == "--") break;
      if (value == "--compiler-arg" || value == "--linker-arg") { ++index; continue; }
      if (value == "-e" || value == "--emit" || value.starts_with("-e=") || value.starts_with("--emit=")) return true;
    }
    return false;
  }
}

#endif
