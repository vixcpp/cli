#ifndef VIX_CLI_UTIL_NATIVE_PATH_TEXT_HPP
#define VIX_CLI_UTIL_NATIVE_PATH_TEXT_HPP

#include <filesystem>
#include <string>
#include <string_view>

namespace vix::cli::util
{
  // Text protocols use UTF-8 on Windows; POSIX path bytes are preserved.
  // No normalization, lookup, source authorization or encoding repair.
  [[nodiscard]] inline std::filesystem::path native_path_from_text(std::string_view value)
  {
    return std::filesystem::path{std::u8string{value.begin(), value.end()}};
  }
  [[nodiscard]] inline std::string native_path_text(const std::filesystem::path &value)
  {
    const auto text = value.generic_u8string();
    return {text.begin(), text.end()};
  }
}

#endif
