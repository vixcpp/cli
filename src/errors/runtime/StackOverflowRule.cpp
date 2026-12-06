/**
 *
 *  @file StackOverflowRule.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira. All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 *
 */
#include <vix/cli/errors/runtime/IRuntimeErrorRule.hpp>
#include <vix/env/Legacy.hpp>
#include <vix/cli/errors/runtime/RuntimeRuleUtils.hpp>

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace vix::cli::errors::runtime
{
  namespace
  {
    enum class StackOverflowKind
    {
      RecursiveCallChain,
      LargeStackAllocation,
      AddressSanitizerStackOverflow,
      GenericStackOverflow,
    };

    StackOverflowKind classify_issue(
        const std::string &log)
    {
      if (icontains(log, "infinite recursion") ||
          icontains(log, "recursive call") ||
          icontains(log, "recursion depth") ||
          icontains(log, "deep recursion"))
      {
        return StackOverflowKind::RecursiveCallChain;
      }

      if (icontains(log, "large stack frame") ||
          icontains(log, "stack allocation") ||
          icontains(log, "stack object") ||
          icontains(log, "alloca"))
      {
        return StackOverflowKind::LargeStackAllocation;
      }

      if (icontains(log, "AddressSanitizer") &&
          (icontains(log, "stack-overflow") ||
           icontains(log, "stack overflow")))
      {
        return StackOverflowKind::
            AddressSanitizerStackOverflow;
      }

      return StackOverflowKind::GenericStackOverflow;
    }

    std::string choose_message(
        const std::string &log)
    {
      switch (classify_issue(log))
      {
      case StackOverflowKind::RecursiveCallChain:
        return "stack exhausted by recursive calls";

      case StackOverflowKind::LargeStackAllocation:
        return "stack exhausted by a large local allocation";

      case StackOverflowKind::AddressSanitizerStackOverflow:
      case StackOverflowKind::GenericStackOverflow:
      default:
        return "stack overflow";
      }
    }

    std::string choose_description(
        const std::string &log)
    {
      switch (classify_issue(log))
      {
      case StackOverflowKind::RecursiveCallChain:
        return "The call stack kept growing because a recursive call chain did not stop soon enough.";

      case StackOverflowKind::LargeStackAllocation:
        return "A local object required more stack memory than the current thread could provide.";

      case StackOverflowKind::AddressSanitizerStackOverflow:
      case StackOverflowKind::GenericStackOverflow:
      default:
        return "The current thread exhausted its available stack memory.";
      }
    }

    std::string choose_hint(
        const std::string &log)
    {
      switch (classify_issue(log))
      {
      case StackOverflowKind::RecursiveCallChain:
        return "check the recursion base case and make sure every recursive call moves toward it";

      case StackOverflowKind::LargeStackAllocation:
        return "move large buffers or containers to the heap and reduce large local object sizes";

      case StackOverflowKind::AddressSanitizerStackOverflow:
      case StackOverflowKind::GenericStackOverflow:
      default:
        return "reduce recursion depth or move large local objects to the heap";
      }
    }

    std::string choose_secondary_hint(
        const std::string &log)
    {
      switch (classify_issue(log))
      {
      case StackOverflowKind::RecursiveCallChain:
        return "consider replacing deep recursion with an iterative algorithm";

      case StackOverflowKind::AddressSanitizerStackOverflow:
        return "run with VIX_LOG_LEVEL=debug to inspect the repeated call frames";

      case StackOverflowKind::LargeStackAllocation:
      case StackOverflowKind::GenericStackOverflow:
      default:
        return {};
      }
    }

    bool may_use_source_hint(
        StackOverflowKind kind)
    {
      /*
       * A recursion location cannot be found reliably by scanning
       * for return statements or ordinary function calls.
       *
       * Source fallback is therefore allowed only for explicit
       * stack-allocation operations.
       */
      return kind ==
             StackOverflowKind::LargeStackAllocation;
    }

    std::vector<std::string>
    source_patterns_for_large_stack_allocation()
    {
      return {
          "alloca(",
          "std::array<",
      };
    }

    bool looks_like_stack_overflow_log(
        const std::string &log)
    {
      return icontains(log, "stack-overflow") ||
             icontains(log, "stack overflow") ||
             icontains(log, "stack exhausted");
    }

  } // namespace

  class StackOverflowRule final
      : public IRuntimeErrorRule
  {
  public:
    bool match(
        const std::string &log,
        const std::filesystem::path &sourceFile) const override
    {
      (void)sourceFile;

      return looks_like_stack_overflow_log(log);
    }

    diagnostics::Diagnostic interpret(
        const std::string &log,
        const std::filesystem::path &sourceFile) const override
    {
      const StackOverflowKind kind =
          classify_issue(log);

      const std::string message =
          choose_message(log);

      const std::string description =
          choose_description(log);

      const std::string hint =
          choose_hint(log);

      const std::string secondaryHint =
          choose_secondary_hint(log);

      RuntimeLocation location =
          find_best_runtime_location(
              log,
              sourceFile);

      if (!location.valid() &&
          may_use_source_hint(kind))
      {
        location =
            find_best_runtime_location_or_source_hint(
                log,
                sourceFile,
                source_patterns_for_large_stack_allocation());
      }

      auto finding = make_runtime_diagnostic("StackOverflowRule", message, description, location,
          {hint, secondaryHint});
      return finding;
    }

  };

  std::unique_ptr<IRuntimeErrorRule>
  makeStackOverflowRule()
  {
    return std::make_unique<
        StackOverflowRule>();
  }
} // namespace vix::cli::errors::runtime
