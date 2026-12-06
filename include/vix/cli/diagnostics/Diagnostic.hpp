#ifndef VIX_CLI_INTERNAL_DIAGNOSTIC_HPP
#define VIX_CLI_INTERNAL_DIAGNOSTIC_HPP

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace vix::cli::diagnostics
{
  enum class Severity { error, warning, note };
  enum class ClaimBasis { observed, backend_reported, interpreted, inferred };

  struct SourceLocation
  {
    std::string file;
    std::optional<std::size_t> line;
    std::optional<std::size_t> column;
    std::optional<std::size_t> endColumn; // exclusive, if reported
    ClaimBasis basis{ClaimBasis::backend_reported};
    std::string role;
    // Supplied only from evidence or a verified build-time snapshot. A renderer
    // must not reopen a possibly changed source file to manufacture a frame.
    std::optional<std::string> sourceLine;
    bool byteColumnsVerified{false};
    // A backend-reported label for this exact span, not inferred by rendering.
    std::string inlineLabel;
  };

  struct RelatedLocation
  {
    SourceLocation location;
    std::string message;
  };

  struct EvidenceReference
  {
    std::string source;
    std::size_t offset{0};
    std::size_t retainedBytes{0};
    bool complete{true};
  };

  struct Diagnostic
  {
    std::string identity; // CLI-internal semantic identity
    std::string domainCode; // original project/package/Registry issue code
    Severity severity{Severity::error};
    ClaimBasis basis{ClaimBasis::observed};
    std::string origin;
    std::string title;
    std::optional<SourceLocation> primary;
    std::vector<RelatedLocation> related;
    std::vector<std::string> notes;
    std::vector<std::string> helps;
    std::vector<EvidenceReference> evidence;
  };

  struct DiagnosticLimits
  {
    std::size_t findings{64};
    std::size_t related{16};
    std::size_t notes{16};
    std::size_t helps{16};
    std::size_t evidence{16};
    std::size_t textBytes{4096};
  };

  // Refuses over-budget data instead of silently truncating a claim. The
  // caller owns the evidence and marks the batch incomplete on refusal.
  [[nodiscard]] bool within_limits(const Diagnostic &diagnostic,
                                   const DiagnosticLimits &limits = {}) noexcept;

  struct DiagnosticBatch
  {
    std::vector<Diagnostic> findings;
    bool complete{true};
    [[nodiscard]] bool add(Diagnostic diagnostic,
                           const DiagnosticLimits &limits = {});
  };
} // namespace vix::cli::diagnostics

#endif
