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
    const auto issue = vix::engine::validate_gnu_sanitizer_options(mode, options);
    if (!issue) return std::nullopt;
    switch (*issue)
    {
    case vix::engine::SanitizerOptionIssue::empty:
      return "Empty raw sanitizer option; use --asan, --ubsan, --tsan, or --san.";
    case vix::engine::SanitizerOptionIssue::unsupported:
      return "Raw sanitizer option cannot be validated; use a supported Vix diagnostic mode.";
    case vix::engine::SanitizerOptionIssue::conflict:
      return "Raw sanitizer option conflicts with the effective Vix diagnostic mode.";
    case vix::engine::SanitizerOptionIssue::invalid_mode:
      return "Unsupported diagnostic mode.";
    }
    return std::nullopt;
  }
}

#endif
