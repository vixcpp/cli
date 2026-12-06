#include <vix/cli/diagnostics/CompilerRulePresentation.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>
#include <iostream>
#include <utility>
namespace vix::cli::diagnostics
{
  void present_compiler_rule(const errors::CompilerError &error,
                             std::string title, std::string suggestion)
  {
    Diagnostic finding;
    finding.identity = "compiler.unrecognized";
    finding.domainCode = "CompilerError";
    finding.origin = "compiler rule";
    finding.basis = ClaimBasis::interpreted;
    finding.severity = error.severity == "warning" ? Severity::warning : Severity::error;
    finding.title = std::move(title);
    SourceLocation location;
    location.file = error.file;
    if (error.line > 0) location.line = static_cast<std::size_t>(error.line);
    if (error.column > 0) location.column = static_cast<std::size_t>(error.column);
    if (error.endColumn > error.column && error.column > 0)
      location.endColumn = static_cast<std::size_t>(error.endColumn) + 1;
    if (!location.file.empty()) finding.primary = std::move(location);
    if (!suggestion.empty()) finding.helps.push_back(std::move(suggestion));
    for (const auto &note : error.relatedNotes)
    {
      if (finding.related.size() == 16) break;
      SourceLocation related;
      related.file = note.file;
      if (note.line > 0) related.line = static_cast<std::size_t>(note.line);
      if (note.column > 0) related.column = static_cast<std::size_t>(note.column);
      related.role = "compiler note";
      finding.related.push_back({std::move(related), note.message});
    }
    if (!within_limits(finding))
    {
      finding.primary.reset(); finding.related.clear(); finding.helps.clear();
      finding.title = "compiler rule interpretation exceeds presentation limits";
      finding.notes = {"Consult the original backend evidence."};
    }
    else if (error.relatedNotes.size() > finding.related.size())
      finding.notes = {"Related compiler notes are incomplete; consult the original backend evidence."};
    present_diagnostic(finding, Category::compiler, std::cerr);
  }
}
