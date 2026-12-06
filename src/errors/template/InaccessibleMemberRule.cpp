/**
 *
 *  @file InaccessibleMemberRule.cpp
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

    bool looks_like_constructor(const std::string &message)
    {
      return icontains(message, "constructor") ||
             icontains(message, "::~") ||
             icontains(message, "ctor");
    }

    std::string choose_hint(const std::string &message)
    {
      (void)message;
      return "access this member through a public API, friend declaration, "
             "or change the access level intentionally";
    }
  } // namespace

  class InaccessibleMemberRule final : public ITemplateErrorRule
  {
  public:
    bool match(const vix::cli::errors::CompilerError &err) const override
    {
      const std::string &message = err.message;

      // Let PrivateConstructorRule (placed earlier) handle constructor cases.
      if (looks_like_constructor(message))
        return false;

      if (icontains(message, "is private within this context"))
        return true;

      if (icontains(message, "is protected within this context"))
        return true;

      if (icontains(message, "private member"))
        return true;

      if (icontains(message, "protected member"))
        return true;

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
          "inaccessible member", suggestion(err));

      return true;
    }
  };

  std::unique_ptr<ITemplateErrorRule> makeInaccessibleMemberRule()
  {
    return std::make_unique<InaccessibleMemberRule>();
  }
} // namespace vix::cli::errors::template_rules
