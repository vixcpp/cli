#ifndef VIX_CLI_INTERNAL_COMPILER_RULE_PRESENTATION_HPP
#define VIX_CLI_INTERNAL_COMPILER_RULE_PRESENTATION_HPP
#include <vix/cli/errors/CompilerError.hpp>
#include <string>
namespace vix::cli::diagnostics
{
  // Compatibility boundary for legacy rule callers. No source search or local
  // formatting: construction delegates to the authoritative renderer.
  void present_compiler_rule(const errors::CompilerError &error,
                             std::string title, std::string suggestion);
}
#endif
