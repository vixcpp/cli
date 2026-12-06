/**
 *
 *  @file HeaderNotFoundRule.cpp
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

  class HeaderNotFoundRule final : public IErrorRule
  {
  public:
    bool match(const CompilerError &err) const override
    {
      const std::string message = to_lower_ascii(err.message);

      const bool hasNotFound =
          message.find("file not found") != std::string::npos ||
          message.find("no such file or directory") != std::string::npos ||
          message.find("cannot open include file") != std::string::npos;

      const bool looksLikeHeader =
          message.find(".hpp") != std::string::npos ||
          message.find(".hh") != std::string::npos ||
          message.find(".hxx") != std::string::npos ||
          message.find(".h") != std::string::npos;

      return hasNotFound && looksLikeHeader;
    }

    std::string suggestion(const vix::cli::errors::CompilerError &) const override
    {
      return "check the include path and make sure the header exists";
    }

    bool handle(
        const CompilerError &err,
        const ErrorContext &ctx) const override
    {
      (void)ctx;
      vix::cli::diagnostics::present_compiler_rule(err,
          "header file not found", suggestion(err));

      return true;
    }
  };

  std::unique_ptr<IErrorRule> makeHeaderNotFoundRule()
  {
    return std::make_unique<HeaderNotFoundRule>();
  }
} // namespace vix::cli::errors
