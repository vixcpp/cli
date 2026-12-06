/**
 *
 *  @file ITemplateErrorRule.hpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 */
#ifndef VIX_I_TEMPLATE_ERROR_RULE_HPP
#define VIX_I_TEMPLATE_ERROR_RULE_HPP

#include <memory>

#include <vix/cli/errors/CompilerError.hpp>
#include <vix/cli/errors/ErrorContext.hpp>

namespace vix::cli::errors::template_rules
{
  /// A single friendly template error rule.
  /// - match(): decides if this rule applies to a compiler error
  /// - suggestion(): returns interpretation data without output
  /// - handle(): compatibility presentation through the common diagnostic boundary
  class ITemplateErrorRule
  {
  public:
    virtual ~ITemplateErrorRule() = default;

    virtual bool match(const vix::cli::errors::CompilerError &err) const = 0;

    // Interpretation data only; the semantic adapter owns presentation.
    virtual std::string suggestion(const CompilerError &) const { return {}; }

    virtual bool handle(
        const vix::cli::errors::CompilerError &err,
        const vix::cli::errors::ErrorContext &ctx) const = 0;
  };

  std::unique_ptr<ITemplateErrorRule> makeDependentTypenameRule();
  std::unique_ptr<ITemplateErrorRule> makeNoTypeNamedRule();
  std::unique_ptr<ITemplateErrorRule> makeTemplateArgumentMismatchRule();
  std::unique_ptr<ITemplateErrorRule> makeSubstitutionFailureRule();
  std::unique_ptr<ITemplateErrorRule> makeConceptConstraintFailureRule();
  std::unique_ptr<ITemplateErrorRule> makeRequiresExpressionFailureRule();
  std::unique_ptr<ITemplateErrorRule> makeNoMatchingOverloadWithConstraintsRule();
  std::unique_ptr<ITemplateErrorRule> makeLambdaCaptureLifetimeRule();
  std::unique_ptr<ITemplateErrorRule> makeCoroutineReturnTypeRule();
  std::unique_ptr<ITemplateErrorRule> makeMissingCoReturnRule();
  std::unique_ptr<ITemplateErrorRule> makeInvalidAwaitableRule();
  std::unique_ptr<ITemplateErrorRule> makeInvalidPromiseTypeRule();
  std::unique_ptr<ITemplateErrorRule> makeNoMemberAwaitReadyRule();
  std::unique_ptr<ITemplateErrorRule> makeNoMemberAwaitSuspendRule();
  std::unique_ptr<ITemplateErrorRule> makeNoMemberAwaitResumeRule();
  std::unique_ptr<ITemplateErrorRule> makeNonVirtualDestructorDeleteRule();
  std::unique_ptr<ITemplateErrorRule> makeObjectSlicingRule();
  std::unique_ptr<ITemplateErrorRule> makeBadOverrideRule();
  std::unique_ptr<ITemplateErrorRule> makeInvalidDowncastRule();
  std::unique_ptr<ITemplateErrorRule> makeAmbiguousOverloadRule();
  std::unique_ptr<ITemplateErrorRule> makeDeletedFunctionRule();
  std::unique_ptr<ITemplateErrorRule> makeInaccessibleMemberRule();
  std::unique_ptr<ITemplateErrorRule> makeIncompleteTypeRule();
  std::unique_ptr<ITemplateErrorRule> makeNoViableConversionRule();
  std::unique_ptr<ITemplateErrorRule> makeConstQualifierRule();
  std::unique_ptr<ITemplateErrorRule> makeInvalidReferenceBindingRule();
  std::unique_ptr<ITemplateErrorRule> makeStaticAssertFailureRule();
  std::unique_ptr<ITemplateErrorRule> makeConstexprEvaluationFailureRule();
  std::unique_ptr<ITemplateErrorRule> makeCtadFailureRule();
  std::unique_ptr<ITemplateErrorRule> makeInvalidInitializerListRule();
  std::unique_ptr<ITemplateErrorRule> makeNarrowingConversionRule();
  std::unique_ptr<ITemplateErrorRule> makeMissingBeginEndRule();
  std::unique_ptr<ITemplateErrorRule> makeOperatorNotFoundRule();
  std::unique_ptr<ITemplateErrorRule> makeInvalidTemplateTemplateArgumentRule();
  std::unique_ptr<ITemplateErrorRule> makeAllocatorValueTypeMismatchRule();
  std::unique_ptr<ITemplateErrorRule> makeTupleVariantAccessRule();
  std::unique_ptr<ITemplateErrorRule> makeInvalidUseOfVoidRule();
  std::unique_ptr<ITemplateErrorRule> makePrivateConstructorRule();
  std::unique_ptr<ITemplateErrorRule> makeMoveOnlyCopyRule();
} // namespace vix::cli::errors::template_rules

#endif
