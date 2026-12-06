#ifndef VIX_CLI_INTERNAL_DIAGNOSTIC_ISSUE_ADAPTERS_HPP
#define VIX_CLI_INTERNAL_DIAGNOSTIC_ISSUE_ADAPTERS_HPP

#include <vix/cli/diagnostics/Diagnostic.hpp>
#include <vix/cli/project/native/NativePackageInstall.hpp>
#include <vix/cli/project/native/RegistryDirectory.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/project/native/PackageCommandRuntime.hpp>
#include <vix/cli/project/native/NativeDependencyMutation.hpp>
#include <vix/cli/distribution/Distribution.hpp>

namespace vix::cli::project::native { struct NativeDevelopmentResult; }

namespace vix::cli::diagnostics
{
  [[nodiscard]] Diagnostic from_native_failure(const project::native::NativeDevelopmentResult &result, std::string title);
  [[nodiscard]] Diagnostic from_package_parse_issue(const project::native::PackageCommandParseIssue &issue);
  [[nodiscard]] Diagnostic from_mutation_issue(const project::native::NativeDependencyMutationIssue &issue);
  inline Diagnostic from_distribution_error(const distribution::Error &issue)
  {
    Diagnostic finding;
    finding.identity = "toolchain.unrecognized";
    finding.domainCode = "DistributionErrorCode:" + std::to_string(static_cast<int>(issue.code));
    finding.origin = "managed distribution";
    finding.title = issue.message;
    return finding;
  }
  [[nodiscard]] Diagnostic from_parse_issue(
    const project::native::ParseIssue &issue);
  [[nodiscard]] Diagnostic from_package_issue(
    const project::native::NativePackageInstallIssue &issue);
  [[nodiscard]] Diagnostic from_registry_issue(
    const project::native::RegistryDirectoryIssue &issue);
} // namespace vix::cli::diagnostics

#endif
