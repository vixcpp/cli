/**
 *
 *  @file ObjectSlicingRule.cpp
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

  class ObjectSlicingRule final : public ITemplateErrorRule
  {
  public:
    bool match(const vix::cli::errors::CompilerError &err) const override
    {
      const std::string &message = err.message;

      return (icontains(message, "slicing") &&
              icontains(message, "object")) ||
             icontains(message, "object slicing") ||
             (icontains(message, "base class") &&
              icontains(message, "copy") &&
              icontains(message, "derived")) ||
             (icontains(message, "derived") &&
              icontains(message, "sliced")) ||
             (icontains(message, "polymorphic") &&
              icontains(message, "copy") &&
              icontains(message, "base"));
    }

    std::string suggestion(const vix::cli::errors::CompilerError &) const override
    {
      return "store polymorphic objects by reference, pointer, or smart pointer to preserve derived behavior";
    }

    bool handle(
        const vix::cli::errors::CompilerError &err,
        const vix::cli::errors::ErrorContext &ctx) const override
    {
      (void)ctx;
      vix::cli::diagnostics::present_compiler_rule(err,
          "object slicing", suggestion(err));

      return true;
    }
  };

  std::unique_ptr<ITemplateErrorRule> makeObjectSlicingRule()
  {
    return std::make_unique<ObjectSlicingRule>();
  }
} // namespace vix::cli::errors::template_rules
