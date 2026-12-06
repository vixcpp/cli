/**
 *
 *  @file VectorOstreamRule.cpp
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

  class VectorOstreamRule final : public IErrorRule
  {
  public:
    bool match(const CompilerError &err) const override
    {
      const std::string message = to_lower_ascii(err.message);

      const bool hasVector =
          message.find("std::vector") != std::string::npos ||
          message.find("vector<") != std::string::npos;

      if (!hasVector)
        return false;

      const bool mentionsOperator =
          message.find("operator<<") != std::string::npos ||
          message.find("operator <<") != std::string::npos;

      const bool noMatchingOperator =
          message.find("no match for") != std::string::npos ||
          message.find("no matching") != std::string::npos ||
          message.find("invalid operands") != std::string::npos ||
          message.find("invalid operands to binary expression") != std::string::npos;

      const bool hasStream =
          message.find("std::ostream") != std::string::npos ||
          message.find("basic_ostream") != std::string::npos ||
          message.find("ostream") != std::string::npos;

      return noMatchingOperator && (mentionsOperator || hasStream);
    }

    std::string suggestion(const vix::cli::errors::CompilerError &) const override
    {
      return "loop over the vector elements or define operator<< for your vector type";
    }

    bool handle(
        const CompilerError &err,
        const ErrorContext &ctx) const override
    {
      (void)ctx;
      vix::cli::diagnostics::present_compiler_rule(err,
          "cannot print std::vector directly", suggestion(err));

      return true;
    }
  };

  std::unique_ptr<IErrorRule> makeVectorOstreamRule()
  {
    return std::make_unique<VectorOstreamRule>();
  }
} // namespace vix::cli::errors
