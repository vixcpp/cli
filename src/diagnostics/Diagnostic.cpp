#include <vix/cli/diagnostics/Diagnostic.hpp>

#include <utility>

namespace vix::cli::diagnostics
{
  namespace
  {
    bool fits(const std::string &text, std::size_t max) noexcept
    { return text.size() <= max; }

    bool fits(const SourceLocation &location, std::size_t max) noexcept
    {
      return fits(location.file, max) && fits(location.role, max) &&
        fits(location.inlineLabel, max) &&
        (!location.sourceLine || fits(*location.sourceLine, max));
    }
  }

  bool within_limits(const Diagnostic &d, const DiagnosticLimits &limits) noexcept
  {
    if (d.related.size() > limits.related || d.notes.size() > limits.notes ||
        d.helps.size() > limits.helps || d.evidence.size() > limits.evidence ||
        !fits(d.identity, limits.textBytes) || !fits(d.domainCode, limits.textBytes) ||
        !fits(d.origin, limits.textBytes) || !fits(d.title, limits.textBytes) ||
        (d.primary && !fits(*d.primary, limits.textBytes))) return false;
    for (const auto &item : d.related)
      if (!fits(item.location, limits.textBytes) || !fits(item.message, limits.textBytes)) return false;
    for (const auto &item : d.notes)
      if (!fits(item, limits.textBytes)) return false;
    for (const auto &item : d.helps)
      if (!fits(item, limits.textBytes)) return false;
    for (const auto &item : d.evidence)
      if (!fits(item.source, limits.textBytes)) return false;
    return true;
  }

  bool DiagnosticBatch::add(Diagnostic diagnostic, const DiagnosticLimits &limits)
  {
    if (findings.size() >= limits.findings || !within_limits(diagnostic, limits))
    {
      complete = false;
      return false;
    }
    findings.push_back(std::move(diagnostic));
    return true;
  }
} // namespace vix::cli::diagnostics
