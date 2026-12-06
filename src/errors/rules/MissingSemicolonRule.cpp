/**
 *
 *  @file MissingSemicolonRule.cpp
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
#include <vix/cli/errors/IErrorRule.hpp>
#include <vix/cli/diagnostics/CompilerRulePresentation.hpp>

#include <algorithm>
#include <cctype>
#include <memory>
#include <string>



namespace vix::cli::errors
{
  namespace
  {
    std::string to_lower_ascii(std::string text)
    {
      std::transform(
          text.begin(),
          text.end(),
          text.begin(),
          [](unsigned char c)
          {
            return static_cast<char>(std::tolower(c));
          });

      return text;
    }
  } // namespace

  class MissingSemicolonRule final : public IErrorRule
  {
  public:
    bool match(const CompilerError &err) const override
    {
      const std::string message = to_lower_ascii(err.message);

      const bool hasExpected =
          message.find("expected") != std::string::npos;

      const bool hasSemicolonToken =
          message.find("';'") != std::string::npos ||
          message.find("‘;’") != std::string::npos ||
          message.find("semicolon") != std::string::npos;

      const bool hasBeforeFallback =
          message.find(";") != std::string::npos &&
          message.find("before") != std::string::npos;

      return hasExpected && (hasSemicolonToken || hasBeforeFallback);
    }

    std::string suggestion(const vix::cli::errors::CompilerError &) const override
    {
      return "add a semicolon at the end of the statement, often on the previous line";
    }

    bool handle(
        const CompilerError &err,
        const ErrorContext &ctx) const override
    {
      (void)ctx;
      vix::cli::diagnostics::present_compiler_rule(err,
          "missing ';'", suggestion(err));

      return true;
    }
  };

  std::unique_ptr<IErrorRule> makeMissingSemicolonRule()
  {
    return std::make_unique<MissingSemicolonRule>();
  }
} // namespace vix::cli::errors
