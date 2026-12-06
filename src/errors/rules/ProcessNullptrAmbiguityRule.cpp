/**
 *
 *  @file ProcessNullptrAmbiguityRule.cpp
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

  class ProcessNullptrAmbiguityRule final : public IErrorRule
  {
  public:
    bool match(const CompilerError &err) const override
    {
      const std::string message = to_lower_ascii(err.message);

      const bool mentionsProcess =
          message.find("process") != std::string::npos;

      if (!mentionsProcess)
        return false;

      const bool noMatching =
          message.find("no matching function for call") != std::string::npos;

      const bool ambiguous =
          message.find("ambiguous") != std::string::npos;

      return noMatching || ambiguous;
    }

    std::string suggestion(const vix::cli::errors::CompilerError &) const override
    {
      return "use an explicit cast or exact argument type to select the intended overload";
    }

    bool handle(
        const CompilerError &err,
        const ErrorContext &ctx) const override
    {
      (void)ctx;
      vix::cli::diagnostics::present_compiler_rule(err,
          "ambiguous process call", suggestion(err));

      return true;
    }
  };

  std::unique_ptr<IErrorRule> makeProcessNullptrAmbiguityRule()
  {
    return std::make_unique<ProcessNullptrAmbiguityRule>();
  }
} // namespace vix::cli::errors
