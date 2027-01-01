#ifndef VIX_CLI_NATIVE_CMAKE_TEXT_HPP
#define VIX_CLI_NATIVE_CMAKE_TEXT_HPP
#include <vix/engine/NativeProject.hpp>
#include <stdexcept>
#include <string>
#include <string_view>

namespace vix::cli::distribution::cmake_detail
{
  inline std::string runtime_name(vix::engine::native::NativeMsvcRuntime value)
  {
    using Runtime = vix::engine::native::NativeMsvcRuntime;
    switch (value)
    {
    case Runtime::dynamic: return "MultiThreadedDLL";
    case Runtime::dynamic_debug: return "MultiThreadedDebugDLL";
    case Runtime::static_: return "MultiThreaded";
    case Runtime::static_debug: return "MultiThreadedDebug";
    }
    throw std::runtime_error("native CMake projection: unknown MSVC runtime requirement");
  }
  struct Text
  {
    std::string value;
    void append(std::string_view text)
    {
      constexpr std::size_t limit = 32u * 1024u * 1024u;
      if (text.size() > limit - value.size())
        throw std::runtime_error("native CMake projection: metadata exceeds its 32 MiB budget");
      value += text;
    }
  };

  // Bracket quoting prevents configure-time command/variable interpretation.
  // Properties interpreted as lists/generator expressions also need escaping
  // at that later boundary; callers must not treat this as list escaping.
  inline std::string literal(std::string_view value)
  {
    if (value.size() > 65536 || value.find('\0') != value.npos || value.find_first_of("\r\n") != value.npos)
      throw std::runtime_error("native CMake projection: metadata scalar is excessive or contains a control line");
    for (unsigned width = 0; width != 16; ++width)
    {
      const std::string equals(width, '=');
      if (value.find("]" + equals + "]") == value.npos)
        return "[" + equals + "[" + std::string{value} + "]" + equals + "]";
    }
    throw std::runtime_error("native CMake projection: metadata scalar exceeds its bracket-escaping budget");
  }
}
#endif
