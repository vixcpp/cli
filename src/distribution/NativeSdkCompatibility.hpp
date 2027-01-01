#ifndef VIX_CLI_NATIVE_SDK_COMPATIBILITY_HPP
#define VIX_CLI_NATIVE_SDK_COMPATIBILITY_HPP
#include <string_view>

namespace vix::cli::distribution::detail
{
  // A deliberately small literal CMake target-name grammar. No expressions,
  // quoting, list delimiters or configure-time interpolation are admitted.
  inline bool valid_sdk_compatibility_name(std::string_view name) noexcept
  {
    if (name.empty() || name.size() > 256 || name.starts_with("vix::") || name.find("::") == name.npos)
      return false;
    while (!name.empty())
    {
      const auto separator = name.find("::");
      const auto part = name.substr(0, separator);
      const auto letter = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; };
      if (part.empty() || !letter(part.front())) return false;
      for (const auto c : part)
        if (!letter(c) && !(c >= '0' && c <= '9') && c != '.' && c != '+' && c != '-') return false;
      if (separator == name.npos) return true;
      name.remove_prefix(separator + 2);
    }
    return false;
  }
}
#endif
