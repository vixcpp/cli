#ifndef VIX_CLI_BUILD_COMPILATION_POLICY_HPP
#define VIX_CLI_BUILD_COMPILATION_POLICY_HPP

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <vix/engine/SanitizerMode.hpp>

namespace vix::cli::build
{
  struct CompilationPolicy
  {
    std::vector<std::string> compileOptions;
    std::vector<std::string> linkOptions;
  };

  inline constexpr std::array<std::string_view, 6> gnu_default_warning_options{
      "-Wall", "-Wextra", "-Wno-unused-parameter", "-Woverloaded-virtual",
      "-Wformat-security", "-Wimplicit-fallthrough"};

  inline constexpr std::array<std::string_view, 2> msvc_default_warning_options{
      "/W4", "/wd4100"};

  enum class DefaultWarningMode { Enabled, Omitted };

  // This policy is used only for Vix-owned GCC/Clang compilation. External
  // build systems retain their own profile and toolchain settings.
  inline CompilationPolicy resolve_gnu_compilation_policy(
      std::string_view profile, vix::engine::SanitizerMode sanitizer,
      DefaultWarningMode warnings = DefaultWarningMode::Enabled)
  {
    CompilationPolicy policy;
    const bool release = profile == "release";
    policy.compileOptions = release ? std::vector<std::string>{"-O3", "-DNDEBUG"}
                                    : std::vector<std::string>{"-O0", "-g"};
    if (warnings == DefaultWarningMode::Enabled)
      for (const auto option : gnu_default_warning_options)
        policy.compileOptions.emplace_back(option);

    if (sanitizer == vix::engine::SanitizerMode::None)
      return policy;

    if (!release && sanitizer == vix::engine::SanitizerMode::Thread)
      policy.compileOptions.front() = "-O1";
    if (release)
      policy.compileOptions.push_back("-g");

    policy.compileOptions.push_back("-fno-omit-frame-pointer");
    policy.compileOptions.push_back("-fno-optimize-sibling-calls");

    const char *instrumentation =
        sanitizer == vix::engine::SanitizerMode::Address ? "address"
        : sanitizer == vix::engine::SanitizerMode::Undefined ? "undefined"
        : sanitizer == vix::engine::SanitizerMode::Thread ? "thread"
                                                        : "address,undefined";
    policy.compileOptions.push_back(std::string{"-fsanitize="} + instrumentation);
    policy.linkOptions.push_back(std::string{"-fsanitize="} + instrumentation);
    if (sanitizer == vix::engine::SanitizerMode::Undefined ||
        sanitizer == vix::engine::SanitizerMode::AddressUndefined)
      policy.compileOptions.push_back("-fno-sanitize-recover=all");
    return policy;
  }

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
