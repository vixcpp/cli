#include <vix/cli/diagnostics/IssueAdapters.hpp>

#include <string>

namespace vix::cli::diagnostics
{
  Diagnostic from_parse_issue(const project::native::ParseIssue &issue)
  {
    Diagnostic diagnostic;
    diagnostic.identity = issue.code == project::native::ParseErrorCode::toml_syntax_error ?
      "manifest.toml_syntax_error" : "manifest.unrecognized";
    diagnostic.domainCode = std::string(project::native::to_string(issue.code));
    diagnostic.origin = "native manifest parser";
    diagnostic.title = issue.message;
    diagnostic.basis = ClaimBasis::observed;
    if (issue.location)
    {
      SourceLocation location;
      location.file = issue.location->source;
      location.line = issue.location->line;
      location.column = issue.location->column;
      location.basis = ClaimBasis::observed;
      diagnostic.primary = std::move(location);
    }
    if (!issue.fieldPath.empty()) diagnostic.notes.push_back("field: " + issue.fieldPath);
    return diagnostic;
  }

  Diagnostic from_package_issue(const project::native::NativePackageInstallIssue &issue)
  {
    Diagnostic diagnostic;
    diagnostic.identity = issue.code == project::native::NativePackageInstallIssueCode::lock_missing ?
      "package.lock_missing" :
      issue.code == project::native::NativePackageInstallIssueCode::offline_content_missing ?
      "package.offline_content_missing" : "package.unrecognized";
    diagnostic.domainCode = "NativePackageInstallIssueCode:" +
      std::to_string(static_cast<int>(issue.code));
    diagnostic.origin = "native package installation";
    diagnostic.title = issue.message;
    diagnostic.basis = ClaimBasis::observed;
    if (!issue.subject.empty()) diagnostic.notes.push_back("subject: " + issue.subject);
    return diagnostic;
  }

  Diagnostic from_registry_issue(const project::native::RegistryDirectoryIssue &issue)
  {
    Diagnostic diagnostic;
    diagnostic.identity = "registry.invalid_directory";
    diagnostic.domainCode = "RegistryDirectoryErrorCode:" +
      std::to_string(static_cast<int>(issue.code));
    diagnostic.origin = "Registry directory";
    diagnostic.title = issue.message;
    diagnostic.basis = ClaimBasis::observed;
    if (!issue.subject.empty()) diagnostic.notes.push_back("subject: " + issue.subject);
    return diagnostic;
  }
} // namespace vix::cli::diagnostics
