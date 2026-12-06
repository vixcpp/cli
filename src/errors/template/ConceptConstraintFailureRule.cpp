/**
 *
 *  @file ConceptConstraintFailureRule.cpp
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
#include <vix/cli/errors/template/ITemplateErrorRule.hpp>
#include <vix/cli/diagnostics/CompilerRulePresentation.hpp>

#include <filesystem>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>



namespace vix::cli::errors::template_rules
{
  namespace
  {
    bool icontains(const std::string &text, const std::string &needle)
    {
      if (needle.empty())
        return true;

      auto lower = [](unsigned char c) -> char
      {
        if (c >= 'A' && c <= 'Z')
          return static_cast<char>(c + ('a' - 'A'));

        return static_cast<char>(c);
      };

      if (text.size() < needle.size())
        return false;

      for (std::size_t i = 0; i + needle.size() <= text.size(); ++i)
      {
        bool ok = true;

        for (std::size_t j = 0; j < needle.size(); ++j)
        {
          if (lower(static_cast<unsigned char>(text[i + j])) !=
              lower(static_cast<unsigned char>(needle[j])))
          {
            ok = false;
            break;
          }
        }

        if (ok)
          return true;
      }

      return false;
    }

    std::string concept_suggestion()
    {
      return "check the type used at the call site; it does not provide the operation required by this concept";
    }
  } // namespace

  class ConceptConstraintFailureRule final : public ITemplateErrorRule
  {
  public:
    bool match(const vix::cli::errors::CompilerError &err) const override
    {
      const std::string &message = err.message;

      return icontains(message, "constraints not satisfied") ||
             icontains(message, "constraint failure") ||
             (icontains(message, "concept") &&
              icontains(message, "not satisfied")) ||
             icontains(message, "requirements not satisfied") ||
             icontains(message, "does not satisfy") ||
             icontains(message, "failed requirement");
    }

    std::string suggestion(const vix::cli::errors::CompilerError &) const override
    { return concept_suggestion(); }

    bool handle(
        const vix::cli::errors::CompilerError &err,
        const vix::cli::errors::ErrorContext &ctx) const override
    {
      (void)ctx;
      vix::cli::diagnostics::present_compiler_rule(err,
          "concept constraint not satisfied", suggestion(err));

      return true;
    }
  };

  std::unique_ptr<ITemplateErrorRule> makeConceptConstraintFailureRule()
  {
    return std::make_unique<ConceptConstraintFailureRule>();
  }
} // namespace vix::cli::errors::template_rules
