/**
 *
 *  @file MissingBeginEndRule.cpp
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

    std::string choose_hint(const std::string &message)
    {
      (void)message;
      return "provide begin()/end(), include the right header, "
             "or iterate over a supported container";
    }
  } // namespace

  class MissingBeginEndRule final : public ITemplateErrorRule
  {
  public:
    bool match(const vix::cli::errors::CompilerError &err) const override
    {
      const std::string &message = err.message;

      if (icontains(message, "'begin' was not declared") ||
          icontains(message, "begin was not declared"))
      {
        return true;
      }

      if (icontains(message, "'end' was not declared") ||
          icontains(message, "end was not declared"))
      {
        return true;
      }

      if (icontains(message, "no matching function for call to") &&
          (icontains(message, "begin(") || icontains(message, "end(")))
      {
        return true;
      }

      if (icontains(message, "invalid range expression"))
        return true;

      if (icontains(message, "range-based") &&
          (icontains(message, "begin") || icontains(message, "end")))
      {
        return true;
      }

      return false;
    }

    std::string suggestion(const vix::cli::errors::CompilerError &err) const override
    {
      return choose_hint(err.message);
    }

    bool handle(
        const vix::cli::errors::CompilerError &err,
        const vix::cli::errors::ErrorContext &ctx) const override
    {
      (void)ctx;
      vix::cli::diagnostics::present_compiler_rule(err,
          "range-for cannot find begin/end", suggestion(err));

      return true;
    }
  };

  std::unique_ptr<ITemplateErrorRule> makeMissingBeginEndRule()
  {
    return std::make_unique<MissingBeginEndRule>();
  }
} // namespace vix::cli::errors::template_rules
