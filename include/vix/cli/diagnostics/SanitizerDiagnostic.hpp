#ifndef VIX_CLI_INTERNAL_SANITIZER_DIAGNOSTIC_HPP
#define VIX_CLI_INTERNAL_SANITIZER_DIAGNOSTIC_HPP
#include <vix/cli/diagnostics/Diagnostic.hpp>
#include <vix/cli/diagnostics/SanitizerEvidence.hpp>
#include <filesystem>
namespace vix::cli::diagnostics
{
  // Only a destination inspection can establish this adapter's input basis.
  // Ordinary stdout/stderr is never supplied as report evidence.
  DiagnosticBatch sanitizer_diagnostics(const ReportInspection &report,
                                         SanitizerKind kind,
                                         const std::filesystem::path &projectRoot = {});
}
#endif
