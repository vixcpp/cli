#ifndef VIX_CLI_INTERNAL_DIAGNOSTIC_ISSUE_ADAPTERS_HPP
#define VIX_CLI_INTERNAL_DIAGNOSTIC_ISSUE_ADAPTERS_HPP

#include <vix/cli/diagnostics/Diagnostic.hpp>
#include <vix/cli/project/native/NativePackageInstall.hpp>
#include <vix/cli/project/native/RegistryDirectory.hpp>
#include <vix/cli/project/native/TomlParser.hpp>

namespace vix::cli::diagnostics
{
  [[nodiscard]] Diagnostic from_parse_issue(
    const project::native::ParseIssue &issue);
  [[nodiscard]] Diagnostic from_package_issue(
    const project::native::NativePackageInstallIssue &issue);
  [[nodiscard]] Diagnostic from_registry_issue(
    const project::native::RegistryDirectoryIssue &issue);
} // namespace vix::cli::diagnostics

#endif
