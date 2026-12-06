/**
 *
 *  @file InvalidAwaitableRule.cpp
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

  class InvalidAwaitableRule final : public ITemplateErrorRule
  {
  public:
    bool match(const vix::cli::errors::CompilerError &err) const override
    {
      const std::string &message = err.message;

      return (icontains(message, "co_await") &&
              icontains(message, "awaitable")) ||
             (icontains(message, "co_await") &&
              icontains(message, "cannot be used")) ||
             (icontains(message, "no member named") &&
              (icontains(message, "await_ready") ||
               icontains(message, "await_suspend") ||
               icontains(message, "await_resume"))) ||
             (icontains(message, "no matching") &&
              icontains(message, "operator co_await")) ||
             icontains(message, "not awaitable") ||
             (icontains(message, "awaiter") &&
              icontains(message, "invalid"));
    }

    std::string suggestion(const vix::cli::errors::CompilerError &) const override
    {
      return "provide operator co_await or await_ready(), await_suspend(), and await_resume()";
    }

    bool handle(
        const vix::cli::errors::CompilerError &err,
        const vix::cli::errors::ErrorContext &ctx) const override
    {
      (void)ctx;
      vix::cli::diagnostics::present_compiler_rule(err,
          "invalid awaitable", suggestion(err));

      return true;
    }
  };

  std::unique_ptr<ITemplateErrorRule> makeInvalidAwaitableRule()
  {
    return std::make_unique<InvalidAwaitableRule>();
  }
} // namespace vix::cli::errors::template_rules
