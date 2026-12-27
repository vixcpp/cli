#include <vix/cli/diagnostics/IssueAdapters.hpp>

#include <string>
#include <string_view>
#include <vix/cli/project/native/NativeDevelopmentRuntime.hpp>

namespace vix::cli::diagnostics
{
  Diagnostic from_native_failure(const project::native::NativeDevelopmentResult &result,
                                        std::string title)
  {
    Diagnostic finding;
    finding.domainCode = "NativeDevelopmentErrorCode:" + std::to_string(static_cast<int>(result.code));
    finding.origin = "native project orchestration";
    finding.title = std::move(title);
    if (result.projectError)
      finding.notes.push_back("project issue: " + std::string(project::to_string(*result.projectError)));
    const bool buildFailure = result.code == project::native::NativeDevelopmentErrorCode::build_failure;
    if (buildFailure) finding.identity = "build.unrecognized";
    // A configure/setup failure can have structured context without any child
    // output. Preserve it; only avoid replay when separate backend evidence exists.
    if (!result.diagnostic.empty() &&
        (!buildFailure || (result.output.empty() && result.stderrOutput.empty())))
    {
      if (result.diagnostic.starts_with("package version has been revoked\n"))
      {
        std::size_t begin = 0;
        while (begin < result.diagnostic.size())
        {
          const auto end = result.diagnostic.find('\n', begin);
          finding.notes.push_back(result.diagnostic.substr(begin,
            end == std::string::npos ? end : end - begin));
          if (end == std::string::npos) break;
          begin = end + 1;
        }
      }
      else finding.notes.push_back(result.diagnostic.substr(0, 4096));
      if (result.diagnostic.size() > 4096)
        finding.notes.push_back("Native failure context exceeds the 4096-byte presentation limit");
    }
    if (!result.captureComplete)
      finding.notes.push_back("Process evidence capture is incomplete");
    return finding;
  }

  Diagnostic from_package_parse_issue(const project::native::PackageCommandParseIssue &issue)
  {
    Diagnostic finding;
    finding.identity = "arguments.unrecognized";
    finding.domainCode = "PackageCommandParseCode:" + std::to_string(static_cast<int>(issue.code));
    finding.origin = "package argument parser";
    finding.title = issue.message;
    return finding;
  }

  Diagnostic from_mutation_issue(const project::native::NativeDependencyMutationIssue &issue)
  {
    if (issue.manifestIssue)
    {
      Diagnostic finding;
      if (const auto *parsed = std::get_if<project::native::ParseIssue>(&*issue.manifestIssue))
        finding = from_parse_issue(*parsed);
      else
      {
        const auto &validated = std::get<project::native::ValidationIssue>(*issue.manifestIssue);
        finding.identity = "manifest.unrecognized";
        finding.domainCode = std::string(project::native::to_string(validated.code));
        finding.title = validated.message;
        finding.basis = ClaimBasis::observed;
        if (!validated.subject.empty()) finding.notes.push_back("subject: " + validated.subject);
        if (validated.location)
        {
          SourceLocation location;
          location.file = validated.location->source;
          location.line = validated.location->line;
          location.column = validated.location->column;
          location.basis = ClaimBasis::observed;
          finding.primary = std::move(location);
        }
      }
      finding.origin = "Git package manifest";
      if (!finding.primary || !finding.primary->line)
      {
        const auto source = finding.primary && !finding.primary->file.empty() ?
          finding.primary->file : "Git vix.package.toml";
        finding.notes.insert(finding.notes.begin(), "source: " + source);
      }
      return finding;
    }
    Diagnostic finding;
    finding.identity = "package.unrecognized";
    finding.domainCode = "NativeDependencyMutationCode:" + std::to_string(static_cast<int>(issue.code));
    finding.origin = "dependency mutation";
    finding.title = issue.message;
    if (issue.code == project::native::NativeDependencyMutationCode::metadata_failure &&
        issue.subject.starts_with("registry:"))
    {
      const std::string_view identity = issue.subject;
      const auto first = identity.find('/', 9);
      const auto second = first == identity.npos ? identity.npos : identity.find('/', first + 1);
      if (first != identity.npos && second != identity.npos)
      {
        finding.notes.push_back("package: " + std::string(identity.substr(first + 1)));
        finding.notes.push_back("registry: " + std::string(identity.substr(9, first - 9)));
      }
      const auto endpoint = finding.title.find(" at https://");
      if (endpoint != std::string::npos)
      {
        finding.notes.push_back("endpoint: " + finding.title.substr(endpoint + 4));
        finding.title.resize(endpoint);
      }
    }
    else if (issue.subject.starts_with("git:"))
      finding.notes.push_back("source: Git repository");
    else if (!issue.subject.empty()) finding.notes.push_back("subject: " + issue.subject);
    finding.notes.insert(finding.notes.end(), issue.notes.begin(), issue.notes.end());
    return finding;
  }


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
    const auto firstLine = issue.message.find('\n');
    diagnostic.title = issue.message.substr(0, firstLine);
    diagnostic.basis = ClaimBasis::observed;
    const bool revoked = diagnostic.title == "package version has been revoked";
    if (!issue.subject.empty()) diagnostic.notes.push_back(
      std::string(revoked ? "package: " : "subject: ") + issue.subject);
    if (firstLine != std::string::npos)
    {
      std::size_t begin = firstLine + 1;
      while (begin < issue.message.size())
      {
        const auto end = issue.message.find('\n', begin);
        diagnostic.notes.push_back(issue.message.substr(begin,
          end == std::string::npos ? end : end - begin));
        if (end == std::string::npos) break;
        begin = end + 1;
      }
    }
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
