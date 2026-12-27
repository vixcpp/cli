#ifndef VIX_CLI_BUILD_COMPILATION_POLICY_HPP
#define VIX_CLI_BUILD_COMPILATION_POLICY_HPP

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <vix/engine/CompilationPolicy.hpp>

namespace vix::cli::build
{
  using vix::engine::CompilationPolicy;
  using vix::engine::DefaultWarningMode;
  using vix::engine::gnu_default_warning_options;
  using vix::engine::msvc_default_warning_options;
  using vix::engine::resolve_gnu_compilation_policy;

  inline std::optional<std::string> validate_raw_sanitizer_options(
      vix::engine::SanitizerMode mode,
      const std::vector<std::string> &options)
  {
    const bool address = mode == vix::engine::SanitizerMode::Address ||
                         mode == vix::engine::SanitizerMode::AddressUndefined;
    const bool undefined = mode == vix::engine::SanitizerMode::Undefined ||
                           mode == vix::engine::SanitizerMode::AddressUndefined;
    const bool thread = mode == vix::engine::SanitizerMode::Thread;
    for (const auto &option : options)
    {
      const bool enable = option.rfind("-fsanitize=", 0) == 0;
      const bool disable = option.rfind("-fno-sanitize=", 0) == 0;
      if (!enable && !disable)
        continue;
      std::string_view names{option};
      names.remove_prefix(enable ? sizeof("-fsanitize=") - 1
                                 : sizeof("-fno-sanitize=") - 1);
      if (names.empty())
        return "Empty raw sanitizer option; use --asan, --ubsan, --tsan, or --san.";
      while (!names.empty())
      {
        const auto comma = names.find(',');
        const auto name = names.substr(0, comma);
        const bool selected = name == "address" ? address
                              : name == "undefined" ? undefined
                              : name == "thread" ? thread
                              : false;
        if (name != "address" && name != "undefined" && name != "thread")
          return "Raw sanitizer option cannot be validated; use a supported Vix diagnostic mode.";
        if ((enable && !selected) || (disable && selected))
          return "Raw sanitizer option conflicts with the effective Vix diagnostic mode.";
        if (comma == std::string_view::npos)
          break;
        names.remove_prefix(comma + 1);
      }
    }
    return std::nullopt;
  }
}

#endif
