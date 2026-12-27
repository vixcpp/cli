#ifndef VIX_CLI_INTERNAL_DIAGNOSTIC_HPP
#define VIX_CLI_INTERNAL_DIAGNOSTIC_HPP
#include <vix/diagnostics/Diagnostic.hpp>
namespace vix::cli::diagnostics
{
  using vix::diagnostics::Severity;
  using vix::diagnostics::ClaimBasis;
  using vix::diagnostics::SourceLocation;
  using vix::diagnostics::RelatedLocation;
  using vix::diagnostics::EvidenceReference;
  using vix::diagnostics::Diagnostic;
  using vix::diagnostics::DiagnosticLimits;
  using vix::diagnostics::DiagnosticBatch;
  using vix::diagnostics::within_limits;
}
#endif
