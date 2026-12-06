#ifndef VIX_CLI_INTERNAL_DIAGNOSTIC_PRESENTATION_HPP
#define VIX_CLI_INTERNAL_DIAGNOSTIC_PRESENTATION_HPP

#include <vix/cli/diagnostics/Catalog.hpp>
#include <vix/cli/diagnostics/Diagnostic.hpp>

#include <iosfwd>

namespace vix::cli::diagnostics
{
  enum class ColorMode { automatic, always, never };
  struct PresentationOptions
  {
    ColorMode color{ColorMode::automatic};
    bool verbose{false};
  };

  // The single internal presentation entry. The caller owns the diagnostic
  // sink (normally stderr), source snapshot, and original process outcome.
  void present_diagnostic(const Diagnostic &diagnostic, Category category,
                          std::ostream &sink,
                          PresentationOptions options = {});
} // namespace vix::cli::diagnostics

#endif
