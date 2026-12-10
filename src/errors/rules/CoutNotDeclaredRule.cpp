/**
 *
 *  @file CoutNotDeclaredRule.cpp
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

  class CoutNotDeclaredRule final : public IErrorRule
  {
  public:
    bool match(const CompilerError &err) const override
    {
      const std::string message = to_lower_ascii(err.message);

      if (message.find("'cout'") == std::string::npos &&
          message.find("‘cout’") == std::string::npos &&
          message.find("std::cout") == std::string::npos)
        return false;

      const bool isUndeclared =
          message.find("undeclared identifier") != std::string::npos ||
          message.find("was not declared in this scope") != std::string::npos ||
          message.find("not declared in this scope") != std::string::npos;

      const bool isMissingStdMember =
          message.find("not a member of") != std::string::npos &&
          message.find("std") != std::string::npos;

      return isUndeclared || isMissingStdMember;
    }

    std::string suggestion(const vix::cli::errors::CompilerError &) const override
    {
      return "If you mean standard output, include <iostream> and use std::cout.";
    }

    bool handle(
        const CompilerError &err,
        const ErrorContext &ctx) const override
    {
      (void)ctx;
      vix::cli::diagnostics::present_compiler_rule(err,
          "cout is not declared", suggestion(err));

      return true;
    }
  };

  std::unique_ptr<IErrorRule> makeCoutNotDeclaredRule()
  {
    return std::make_unique<CoutNotDeclaredRule>();
  }
} // namespace vix::cli::errors
