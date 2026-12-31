#ifndef VIX_CLI_UTIL_UTF8_HPP
#define VIX_CLI_UTIL_UTF8_HPP

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace vix::cli::util
{
  // Encoding validation only: callers retain NUL, path and protocol policies.
  [[nodiscard]] inline bool valid_utf8(std::string_view value) noexcept
  {
    std::size_t index = 0;
    while (index < value.size())
    {
      const auto first = static_cast<unsigned char>(value[index]);
      if (first <= 0x7fu) { ++index; continue; }

      std::size_t count = 0;
      std::uint32_t codepoint = 0;
      if (first >= 0xc2u && first <= 0xdfu) { count = 2; codepoint = first & 0x1fu; }
      else if (first >= 0xe0u && first <= 0xefu) { count = 3; codepoint = first & 0x0fu; }
      else if (first >= 0xf0u && first <= 0xf4u) { count = 4; codepoint = first & 0x07u; }
      else return false;
      if (count > value.size() - index) return false;
      for (std::size_t offset = 1; offset < count; ++offset)
      {
        const auto next = static_cast<unsigned char>(value[index + offset]);
        if ((next & 0xc0u) != 0x80u) return false;
        codepoint = (codepoint << 6u) | (next & 0x3fu);
      }
      if ((count == 3 && codepoint < 0x800u) || (count == 4 && codepoint < 0x10000u) ||
          (codepoint >= 0xd800u && codepoint <= 0xdfffu) || codepoint > 0x10ffffu)
        return false;
      index += count;
    }
    return true;
  }
}

#endif
