#include <vix/cli/errors/RawLogDetectors.hpp>
#include <vix/cli/errors/ErrorContext.hpp>
#include <vix/cli/errors/ErrorPipeline.hpp>
#include <vix/cli/errors/RulesFactory.hpp>

#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <csignal>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
  std::string diagnose(
      const std::string &log,
      const std::filesystem::path &source = {},
      const vix::cli::errors::RuntimeCrashEvidence &evidence =
          {true, SIGABRT})
  {
    std::ostringstream captured;
    auto *const previous = std::cerr.rdbuf(captured.rdbuf());

    const bool handled =
        vix::cli::errors::RawLogDetectors::handleRuntimeCrash(
            log,
            source,
            "runtime diagnostic test",
            evidence);

    std::cerr.rdbuf(previous);

    if (!handled)
      throw std::runtime_error("runtime log was not handled");

    return captured.str();
  }

  std::string diagnose_compiler(
      const std::string &message,
      const std::filesystem::path &source)
  {
    vix::cli::errors::CompilerError error;
    error.file = source.string();
    error.line = 1;
    error.column = 1;
    error.message = message;

    vix::cli::errors::ErrorContext context;
    context.sourceFile = source;

    vix::cli::errors::ErrorPipeline pipeline;
    std::ostringstream captured;
    auto *const previous = std::cerr.rdbuf(captured.rdbuf());
    const bool handled = pipeline.tryHandle({error}, context);
    std::cerr.rdbuf(previous);

    if (!handled)
      throw std::runtime_error("compiler diagnostic was not handled");

    return captured.str();
  }

  void expect_contains(
      const std::string &text,
      const std::string &needle)
  {
    if (text.find(needle) == std::string::npos)
      throw std::runtime_error("missing diagnostic text: " + needle);
  }

  void expect_not_contains(
      const std::string &text,
      const std::string &needle)
  {
    if (text.find(needle) != std::string::npos)
      throw std::runtime_error("unexpected diagnostic text: " + needle);
  }
} // namespace

int main()
{
  try
  {
    const auto checkCompilerPresentation = [](const auto &rule) {
      vix::cli::errors::CompilerError error;
      error.file = "unavailable.cpp";
      error.line = 8;
      error.column = 0;
      error.message = "fixture diagnostic";
      vix::cli::errors::ErrorContext context;
      std::ostringstream output;
      auto *previous = std::cerr.rdbuf(output.rdbuf());
      const bool handled = rule->handle(error, context);
      std::cerr.rdbuf(previous);
      if (!handled) throw std::runtime_error("compiler compatibility rule declined rendering");
      expect_contains(output.str(), "error[C0000]:");
      expect_contains(output.str(), "--> unavailable.cpp:8\n");
      expect_not_contains(output.str(), "unavailable.cpp:8:1");
      expect_not_contains(output.str(), "hint: ");
      expect_not_contains(output.str(), "\033");
      const auto help = rule->suggestion(error);
      if (!help.empty()) expect_contains(output.str(), "= help: " + help);
    };
    checkCompilerPresentation(vix::cli::errors::makeCoutNotDeclaredRule());
    checkCompilerPresentation(vix::cli::errors::makeDanglingStringViewRule());
    checkCompilerPresentation(vix::cli::errors::makeDeleteMismatchRule());
    checkCompilerPresentation(vix::cli::errors::makeHeaderNotFoundRule());
    checkCompilerPresentation(vix::cli::errors::makeMissingSemicolonRule());
    checkCompilerPresentation(vix::cli::errors::makeProcessNullptrAmbiguityRule());
    checkCompilerPresentation(vix::cli::errors::makeReturnLocalRefRule());
    checkCompilerPresentation(vix::cli::errors::makeSharedPtrRawPtrMisuseRule());
    checkCompilerPresentation(vix::cli::errors::makeUniquePtrCopyRule());
    checkCompilerPresentation(vix::cli::errors::makeUseAfterMoveRule());
    checkCompilerPresentation(vix::cli::errors::makeUseOfUninitializedRule());
    checkCompilerPresentation(vix::cli::errors::makeVectorOstreamRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeAllocatorValueTypeMismatchRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeAmbiguousOverloadRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeBadOverrideRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeConstQualifierRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeConstexprEvaluationFailureRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeCoroutineReturnTypeRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeCtadFailureRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeDeletedFunctionRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeDependentTypenameRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeInaccessibleMemberRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeIncompleteTypeRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeInvalidAwaitableRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeInvalidDowncastRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeInvalidInitializerListRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeInvalidPromiseTypeRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeInvalidReferenceBindingRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeInvalidTemplateTemplateArgumentRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeInvalidUseOfVoidRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeLambdaCaptureLifetimeRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeMissingBeginEndRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeMissingCoReturnRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeMoveOnlyCopyRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeNarrowingConversionRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeNoMatchingOverloadWithConstraintsRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeNoMemberAwaitReadyRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeNoMemberAwaitResumeRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeNoMemberAwaitSuspendRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeNoTypeNamedRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeNoViableConversionRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeNonVirtualDestructorDeleteRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeObjectSlicingRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeOperatorNotFoundRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makePrivateConstructorRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeRequiresExpressionFailureRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeStaticAssertFailureRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeSubstitutionFailureRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeTemplateArgumentMismatchRule());
    checkCompilerPresentation(vix::cli::errors::template_rules::makeTupleVariantAccessRule());

    checkCompilerPresentation(vix::cli::errors::template_rules::makeConceptConstraintFailureRule());
    vix::cli::errors::ErrorPipeline explanations;
    vix::cli::errors::CompilerError explained;
    explained.message = "use of deleted function 'std::unique_ptr<int>::unique_ptr(const std::unique_ptr<int>&)'";
    std::ostringstream explanationOutput;
    auto *priorOutput = std::cerr.rdbuf(explanationOutput.rdbuf());
    const auto ownershipHelp = explanations.suggestion(explained);
    std::cerr.rdbuf(priorOutput);
    expect_contains(ownershipHelp, "std::move to transfer ownership");
    if (!explanationOutput.str().empty()) throw std::runtime_error("data-only rule rendered output");
    explained.message = "std::unique_ptr<int> operation is deleted";
    if (vix::cli::errors::makeUniquePtrCopyRule()->match(explained))
      throw std::runtime_error("deleted unique_ptr operation was mistaken for a copy");
    explained.message = "call to deleted constructor of 'unique_ptr<int>'";
    explained.relatedNotes = {{"memory", 1, 1, "unique_ptr(const unique_ptr&) = delete"}};
    if (!vix::cli::errors::makeUniquePtrCopyRule()->match(explained))
      throw std::runtime_error("Clang copy-constructor note was lost");
    explained.relatedNotes.clear();
    explained.message = "template argument deduction/substitution failed";
    expect_contains(explanations.suggestion(explained), "template constraints");
    explained.message = "candidate template ignored: constraints not satisfied";
    if (vix::cli::errors::template_rules::makeSubstitutionFailureRule()->match(explained))
      throw std::runtime_error("constraint rejection was mistaken for substitution failure");
    explained.message = "type/value mismatch at argument 2";
    if (vix::cli::errors::template_rules::makeInvalidTemplateTemplateArgumentRule()->match(explained))
      throw std::runtime_error("value argument mismatch was mistaken for a template-template argument");
    explained.message = "class Widget has no member named 'typecast'";
    if (vix::cli::errors::template_rules::makeNoTypeNamedRule()->match(explained))
      throw std::runtime_error("ordinary missing member was mistaken for a nested type");
    explained.message = "missing 'typename' prior to dependent type name 'T::value_type'";
    if (!vix::cli::errors::template_rules::makeDependentTypenameRule()->match(explained))
      throw std::runtime_error("Clang dependent typename evidence was lost");
    explained.message = "no member named 'await_ready' in 'Task'";
    expect_contains(explanations.suggestion(explained), "define await_ready()");
    explained.message = "constraints not satisfied";
    expect_contains(explanations.suggestion(explained), "failed constraint");
    expect_not_contains(explanations.suggestion(explained), "does not provide the operation");
    explained.message = "'print_cout' was not declared in this scope";
    if (vix::cli::errors::makeCoutNotDeclaredRule()->match(explained))
      throw std::runtime_error("cout rule matched an unrelated identifier");
    explained.message = "'cout' was not declared in this scope";
    if (!vix::cli::errors::makeCoutNotDeclaredRule()->match(explained))
      throw std::runtime_error("cout rule lost an exact compiler identifier");
    explained.message = "unknown backend diagnostic";
    if (!explanations.suggestion(explained).empty()) throw std::runtime_error("unknown diagnostic gained a speculative suggestion");

    // Program output cannot attest to its own origin, even with an observed
    // signal. Exercise every legacy rule trigger through the production gate.
    const std::vector<std::string> untrustedMessages = {
      "terminate called without an active exception std::thread", // ThreadJoinableRule
      "WARNING: ThreadSanitizer: data race", // DataRaceRule
      "WARNING: ThreadSanitizer: lock-order-inversion", // DeadlockRule
      "condition_variable wait failed", // ConditionVariableMisuseRule
      "unlock of an unlocked mutex", // MutexMisuseRule
      "std::future_error: Broken promise", // FuturePromiseRule
      "Resource temporarily unavailable std::thread", // ThreadCreationFailureRule
      "stack-use-after-scope detached thread", // DetachedThreadLifetimeRule
      "front() called on empty vector", // EmptyContainerFrontBackRule
      "std::out_of_range what(): index", // OutOfRangeAccessRule
      "attempt to dereference a past-the-end iterator", // InvalidIteratorDereferenceRule
      "invalidated iterator", // IteratorInvalidationRule
      "string_view stack-use-after-scope", // StringViewDanglingRuntimeRule
      "span stack-use-after-scope", // SpanLifetimeRule
      "double free", // DoubleFreeRule
      "free(): invalid pointer", // InvalidFreeRule
      "heap-use-after-free", // UseAfterFreeRule
      "LeakSanitizer: detected memory leaks", // MemoryLeakRule
      "heap-buffer-overflow", // BufferOverflowRule
      "AddressSanitizer: stack-overflow", // StackOverflowRule
      "member access within null pointer", // NullPointerRule
      "division by zero", // DivisionByZeroRule
      "signed integer overflow", // IntegerOverflowRule
      "use-of-uninitialized-value", // UninitializedMemoryRule
      "misaligned address", // MisalignedAccessRule
      "std::bad_cast", // InvalidCastRule
      "pure virtual method called", // PureVirtualCallRule
      "filesystem error", // FilesystemRuntimeRule
      "Permission denied", // PermissionDeniedRule
      "No such file or directory", // ResourceNotFoundRule
      "Address already in use", // AddressAlreadyInUseRule
      "Broken pipe", // BrokenPipeRule
      "Connection timed out", // TimeoutRuntimeRule
      "json.exception.parse_error", // JsonParseRuntimeRule
      "configuration parse error", // ConfigParseRuntimeRule
      "terminate called after throwing an instance of 'std::runtime_error'", // UncaughtExceptionRuntimeRule
      "Segmentation fault", // SegfaultRule
      "Aborted", // AbortRule
      "std::bad_variant_access", // BadVariantAccessRule
    };
    for (const auto &message : untrustedMessages)
    {
      if (vix::cli::errors::RawLogDetectors::hasAuthoritativeRuntimeEvidence(message, {}))
        throw std::runtime_error("program text acquired authoritative provenance");
      std::ostringstream output;
      auto *previous = std::cerr.rdbuf(output.rdbuf());
      const bool handled = vix::cli::errors::RawLogDetectors::handleRuntimeCrash(
          message, {}, "untrusted output", {});
      std::cerr.rdbuf(previous);
      if (handled || !output.str().empty())
        throw std::runtime_error("untrusted runtime message was classified: " + message);
      const auto signaled = diagnose(message, {}, {true, SIGABRT});
      expect_contains(signaled, "error[R4001]: program terminated by signal");
      expect_not_contains(signaled, "error[R100");
      expect_not_contains(signaled, "error[R200");
    }
    const auto source = std::filesystem::path{"virtual-source.cpp"};
    const std::string uniquePtr = diagnose_compiler(
        "use of deleted function 'std::unique_ptr<int>::unique_ptr(const std::unique_ptr<int>&)'",
        source);
    expect_contains(uniquePtr, "std::unique_ptr cannot be copied");

    const std::string substitution = diagnose_compiler(
        "template argument deduction/substitution failed",
        source);
    expect_contains(substitution, "template substitution failed");

    const std::string awaitReady = diagnose_compiler(
        "no member named 'await_ready' in 'Task'",
        source);
    expect_contains(awaitReady, "missing await_ready");

  }
  catch (const std::exception &error)
  {
    std::cerr << "RuntimeDiagnosticsTests: " << error.what() << "\n";
    return 1;
  }

  return 0;
}
