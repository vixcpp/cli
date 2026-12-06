/**
 *
 *  @file NullPointerRule.cpp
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
    std::string choose_message(const std::string &log)
    {
      (void)log;
      return "null pointer dereference";
    }

    std::string choose_hint(const std::string &log)
    {
      (void)log;
      return "check pointers before dereferencing them";
    }

    std::vector<std::string> source_patterns_for_null_pointer()
    {
      return {
          "= nullptr",
          "nullptr",
          ".get()",
          "std::unique_ptr",
          "std::shared_ptr",
          "->",
          "*",
      };
    }

    bool looks_like_null_pointer_log(const std::string &log)
    {
      if (icontains(log, "null pointer") ||
          icontains(log, "member access within null pointer") ||
          icontains(log, "load of null pointer") ||
          icontains(log, "store to null pointer"))
      {
        return true;
      }

      if (icontains(log, "SEGV_MAPERR") && icontains(log, "0x0"))
        return true;

      if (icontains(log, "address 0x0") &&
          (icontains(log, "SIGSEGV") || icontains(log, "segmentation")))
      {
        return true;
      }

      return false;
    }
  } // namespace

  class NullPointerRule final : public IRuntimeErrorRule
  {
  public:
    bool match(
        const std::string &log,
        const std::filesystem::path &sourceFile) const override
    {
      (void)sourceFile;
      return looks_like_null_pointer_log(log);
    }

    diagnostics::Diagnostic interpret(
        const std::string &log,
        const std::filesystem::path &sourceFile) const override
    {
      const std::string message = choose_message(log);

      RuntimeLocation location = find_best_runtime_location(log, sourceFile);

      if (!location.valid())
      {
        location = find_best_runtime_location_or_source_hint(
            log,
            sourceFile,
            source_patterns_for_null_pointer());
      }

      return make_runtime_diagnostic("NullPointerRule", message, "", location,
          {
              choose_hint(log),
              "prefer references, std::optional, or smart pointers with explicit null checks",
          });
    }

  };

  std::unique_ptr<IRuntimeErrorRule> makeNullPointerRule()
  {
    return std::make_unique<NullPointerRule>();
  }
} // namespace vix::cli::errors::runtime
