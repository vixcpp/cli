/**
 *
 *  @file ResourceNotFoundRule.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 *
 */
#include <vix/cli/errors/runtime/IRuntimeErrorRule.hpp>
#include <vix/cli/errors/runtime/RuntimeRuleUtils.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace vix::cli::errors::runtime
{
  namespace
  {
    bool looks_like_resource_not_found_log(const std::string &log)
    {
      return icontains(log, "asset file not found") ||
             icontains(log, "resource not found") ||
             icontains(log, "file not found") ||
             icontains(log, "no such file or directory");
    }

    bool looks_like_load_failure(const std::string &log)
    {
      return icontains(log, "load failed") ||
             icontains(log, "failed to load") ||
             icontains(log, "open failed") ||
             icontains(log, "failed to open");
    }
  } // namespace

  class ResourceNotFoundRule final : public IRuntimeErrorRule
  {
  public:
    bool match(
        const std::string &log,
        const std::filesystem::path &sourceFile) const override
    {
      (void)sourceFile;

      return looks_like_resource_not_found_log(log) ||
             (looks_like_load_failure(log) && icontains(log, "not found"));
    }

    diagnostics::Diagnostic interpret(
        const std::string &log,
        const std::filesystem::path &sourceFile) const override
    {
      (void)log;
      (void)sourceFile;
      return make_runtime_diagnostic("ResourceNotFoundRule", "required resource not found", "", {},
          {"check the path used to load the resource",
           "ensure the file exists relative to the working directory or configured asset root"});
    }

  };

  std::unique_ptr<IRuntimeErrorRule> makeResourceNotFoundRule()
  {
    return std::make_unique<ResourceNotFoundRule>();
  }
} // namespace vix::cli::errors::runtime
