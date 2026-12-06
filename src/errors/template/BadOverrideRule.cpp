/**
 *
 *  @file BadOverrideRule.cpp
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

#include <memory>
#include <string>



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
  } // namespace

  class BadOverrideRule final : public ITemplateErrorRule
  {
  public:
    bool match(const vix::cli::errors::CompilerError &err) const override
    {
      const std::string &message = err.message;

      return (icontains(message, "override") &&
              icontains(message, "does not override")) ||
             (icontains(message, "marked") &&
              icontains(message, "override") &&
              icontains(message, "but does not override")) ||
             (icontains(message, "no member function declared in") &&
              icontains(message, "override")) ||
             icontains(message, "hides overloaded virtual function") ||
             (icontains(message, "different qualifiers") &&
              icontains(message, "override"));
    }

    std::string suggestion(const vix::cli::errors::CompilerError &) const override
    {
      return "make the derived function signature match the virtual function in the base class";
    }

    bool handle(
        const vix::cli::errors::CompilerError &err,
        const vix::cli::errors::ErrorContext &ctx) const override
    {
      (void)ctx;
      vix::cli::diagnostics::present_compiler_rule(err,
          "invalid override", suggestion(err));

      return true;
    }
  };

  std::unique_ptr<ITemplateErrorRule> makeBadOverrideRule()
  {
    return std::make_unique<BadOverrideRule>();
  }
} // namespace vix::cli::errors::template_rules
