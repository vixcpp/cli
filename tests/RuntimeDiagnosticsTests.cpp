#include <vix/cli/errors/RawLogDetectors.hpp>
#include <vix/cli/errors/ErrorContext.hpp>
#include <vix/cli/errors/ErrorPipeline.hpp>
#include <vix/cli/errors/RulesFactory.hpp>
#include <vix/cli/errors/runtime/RuntimeRuleUtils.hpp>
#include <vix/cli/errors/runtime/IRuntimeErrorRule.hpp>

#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <csignal>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

namespace
{
  std::string diagnose(
      const std::string &log,
      const std::filesystem::path &source = {},
      const vix::cli::errors::RuntimeCrashEvidence &evidence =
          {true, SIGABRT, true})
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

    // Every legacy runtime rule is now a data producer, tested independently
    // of precedence and of the caller's provenance gate.
    int runtimePredicateFailures = 0;
    const auto checkRuntimeRule = [&](const auto &rule, const std::string &name,
                                     const std::string &log) {
      std::ostringstream captured;
      auto *previous = std::cerr.rdbuf(captured.rdbuf());
      const auto finding = rule->interpret(log, {});
      std::cerr.rdbuf(previous);
      if (!captured.str().empty() || finding.title.empty() ||
          finding.domainCode != name || !vix::cli::diagnostics::within_limits(finding))
        throw std::runtime_error("runtime data contract: " + name);
      if (!rule->match(log, {}) || rule->match("ordinary successful program output", {}))
        { std::cerr << "runtime predicate fixture: " << name << "\n"; ++runtimePredicateFailures; }
    };
    checkRuntimeRule(vix::cli::errors::runtime::makeThreadJoinableRule(), "ThreadJoinableRule", "terminate called without an active exception std::thread");
    checkRuntimeRule(vix::cli::errors::runtime::makeDataRaceRule(), "DataRaceRule", "WARNING: ThreadSanitizer: data race");
    checkRuntimeRule(vix::cli::errors::runtime::makeDeadlockRule(), "DeadlockRule", "WARNING: ThreadSanitizer: lock-order-inversion");
    checkRuntimeRule(vix::cli::errors::runtime::makeConditionVariableMisuseRule(), "ConditionVariableMisuseRule", "condition_variable wait failed");
    checkRuntimeRule(vix::cli::errors::runtime::makeMutexMisuseRule(), "MutexMisuseRule", "unlock of an unlocked mutex");
    checkRuntimeRule(vix::cli::errors::runtime::makeFuturePromiseRule(), "FuturePromiseRule", "std::future_error: Broken promise");
    checkRuntimeRule(vix::cli::errors::runtime::makeThreadCreationFailureRule(), "ThreadCreationFailureRule", "Resource temporarily unavailable std::thread");
    checkRuntimeRule(vix::cli::errors::runtime::makeDetachedThreadLifetimeRule(), "DetachedThreadLifetimeRule", "stack-use-after-scope detached thread");
    checkRuntimeRule(vix::cli::errors::runtime::makeEmptyContainerFrontBackRule(), "EmptyContainerFrontBackRule", "front() called on empty vector");
    checkRuntimeRule(vix::cli::errors::runtime::makeOutOfRangeAccessRule(), "OutOfRangeAccessRule", "std::out_of_range what(): index");
    checkRuntimeRule(vix::cli::errors::runtime::makeInvalidIteratorDereferenceRule(), "InvalidIteratorDereferenceRule", "attempt to dereference a past-the-end iterator");
    checkRuntimeRule(vix::cli::errors::runtime::makeIteratorInvalidationRule(), "IteratorInvalidationRule", "invalidated iterator");
    checkRuntimeRule(vix::cli::errors::runtime::makeStringViewDanglingRuntimeRule(), "StringViewDanglingRuntimeRule", "string_view stack-use-after-scope");
    checkRuntimeRule(vix::cli::errors::runtime::makeSpanLifetimeRule(), "SpanLifetimeRule", "span stack-use-after-scope");
    checkRuntimeRule(vix::cli::errors::runtime::makeDoubleFreeRule(), "DoubleFreeRule", "double free");
    checkRuntimeRule(vix::cli::errors::runtime::makeInvalidFreeRule(), "InvalidFreeRule", "free(): invalid pointer");
    checkRuntimeRule(vix::cli::errors::runtime::makeUseAfterFreeRule(), "UseAfterFreeRule", "heap-use-after-free");
    checkRuntimeRule(vix::cli::errors::runtime::makeMemoryLeakRule(), "MemoryLeakRule", "LeakSanitizer: detected memory leaks");
    checkRuntimeRule(vix::cli::errors::runtime::makeBufferOverflowRule(), "BufferOverflowRule", "heap-buffer-overflow");
    checkRuntimeRule(vix::cli::errors::runtime::makeStackOverflowRule(), "StackOverflowRule", "AddressSanitizer: stack-overflow");
    checkRuntimeRule(vix::cli::errors::runtime::makeNullPointerRule(), "NullPointerRule", "member access within null pointer");
    checkRuntimeRule(vix::cli::errors::runtime::makeDivisionByZeroRule(), "DivisionByZeroRule", "division by zero");
    checkRuntimeRule(vix::cli::errors::runtime::makeIntegerOverflowRule(), "IntegerOverflowRule", "signed integer overflow");
    checkRuntimeRule(vix::cli::errors::runtime::makeUninitializedMemoryRule(), "UninitializedMemoryRule", "use-of-uninitialized-value");
    checkRuntimeRule(vix::cli::errors::runtime::makeMisalignedAccessRule(), "MisalignedAccessRule", "misaligned address");
    checkRuntimeRule(vix::cli::errors::runtime::makeInvalidCastRule(), "InvalidCastRule", "std::bad_cast");
    checkRuntimeRule(vix::cli::errors::runtime::makePureVirtualCallRule(), "PureVirtualCallRule", "pure virtual method called");
    checkRuntimeRule(vix::cli::errors::runtime::makeFilesystemRuntimeRule(), "FilesystemRuntimeRule", "filesystem error");
    checkRuntimeRule(vix::cli::errors::runtime::makePermissionDeniedRule(), "PermissionDeniedRule", "Permission denied");
    checkRuntimeRule(vix::cli::errors::runtime::makeResourceNotFoundRule(), "ResourceNotFoundRule", "No such file or directory");
    checkRuntimeRule(vix::cli::errors::runtime::makeAddressAlreadyInUseRule(), "AddressAlreadyInUseRule", "Address already in use");
    checkRuntimeRule(vix::cli::errors::runtime::makeBrokenPipeRule(), "BrokenPipeRule", "Broken pipe");
    checkRuntimeRule(vix::cli::errors::runtime::makeTimeoutRuntimeRule(), "TimeoutRuntimeRule", "Connection timed out");
    checkRuntimeRule(vix::cli::errors::runtime::makeJsonParseRuntimeRule(), "JsonParseRuntimeRule", "json.exception.parse_error");
    checkRuntimeRule(vix::cli::errors::runtime::makeConfigParseRuntimeRule(), "ConfigParseRuntimeRule", "configuration parse error");
    checkRuntimeRule(vix::cli::errors::runtime::makeUncaughtExceptionRuntimeRule(), "UncaughtExceptionRuntimeRule", "terminate called after throwing an instance of 'std::runtime_error'");
    checkRuntimeRule(vix::cli::errors::runtime::makeSegfaultRule(), "SegfaultRule", "Segmentation fault");
    checkRuntimeRule(vix::cli::errors::runtime::makeAbortRule(), "AbortRule", "Aborted");

    if (runtimePredicateFailures) throw std::runtime_error("runtime predicate fixtures failed");

    const std::string addressInUse = diagnose(
        "13:16:41 [vix] [error] [http] listener init failed on port 8081: Address already in use\n"
        "terminate called after throwing an instance of 'std::runtime_error'\n"
        "  what(): Server startup failed on port 8081: Address already in use\n"
        "Aborted (core dumped)\n");
    expect_contains(addressInUse, "port is already in use");
    expect_contains(addressInUse, "port 8081");
    expect_not_contains(addressInUse, "port 16");

    expect_contains(diagnose("ERROR: AddressSanitizer: heap-buffer-overflow\n"),
                    "heap-buffer-overflow");
    expect_contains(diagnose("free(): double free detected in tcache 2\n"),
                    "double free");
    expect_contains(diagnose("free(): invalid pointer\n"),
                    "invalid free");
    expect_contains(diagnose("ERROR: AddressSanitizer: heap-use-after-free\n"),
                    "use-after-free");

    const std::string useAfterFreeCollision = diagnose(
        "ERROR: AddressSanitizer: heap-use-after-free\n"
        "SEGV on unknown address\n"
        "==123==ABORTING\n");
    expect_contains(useAfterFreeCollision, "use-after-free");
    expect_not_contains(useAfterFreeCollision, "segmentation fault");
    expect_not_contains(useAfterFreeCollision, "application stopped");

    const std::string uninitialized = diagnose(
        "WARNING: MemorySanitizer: use-of-uninitialized-value\n");
    expect_contains(uninitialized, "uninitialized memory read");
    expect_not_contains(uninitialized, "log:");

#ifdef _WIN32
    if (_putenv_s("VIX_LOG_LEVEL", "debug") != 0)
      throw std::runtime_error("set log level failed");
#else
    if (setenv("VIX_LOG_LEVEL", "debug", 1) != 0)
      throw std::runtime_error("set log level failed");
#endif
    const std::string debugUninitialized = diagnose(
        "WARNING: MemorySanitizer: use-of-uninitialized-value\n");
#ifdef _WIN32
    if (_putenv_s("VIX_LOG_LEVEL", "") != 0)
      throw std::runtime_error("clear log level failed");
#else
    if (unsetenv("VIX_LOG_LEVEL") != 0)
      throw std::runtime_error("clear log level failed");
#endif
    expect_contains(debugUninitialized, "log:");
    expect_contains(diagnose("Segmentation fault (core dumped)\n"),
                    "segmentation fault");
    expect_contains(diagnose("Aborted (core dumped)\n"),
                    "application stopped");
    expect_contains(diagnose(
                        "terminate called after throwing an instance of 'std::runtime_error'\n"
                        "  what(): service startup failed\n"),
                    "operation failed");
    expect_contains(diagnose(
                        "main.cpp:7:3: runtime error: signed integer overflow\n"),
                    "signed integer overflow");

    const auto source =
        std::filesystem::temp_directory_path() /
        "vix-runtime-diagnostics-location.cpp";
    {
      std::ofstream output(source);
      output << "int main() { return 0; }\n";
      output << "int value = 1;\n";
    }

    const auto unknownColumn = vix::cli::errors::runtime::makeDivisionByZeroRule()->interpret(
        source.string() + ":2: runtime error: division by zero", source);
    if (!unknownColumn.primary || unknownColumn.primary->line != 2 || unknownColumn.primary->column)
      throw std::runtime_error("unknown column was invented");
    {
      std::ofstream output(source, std::ios::app);
      output << "int quotient = 1 / 2;\n";
    }
    const auto inferred = vix::cli::errors::runtime::makeDivisionByZeroRule()->interpret("division by zero", source);
    if (!inferred.primary || inferred.primary->basis != vix::cli::diagnostics::ClaimBasis::inferred ||
        inferred.primary->line || inferred.primary->column || inferred.primary->sourceLine)
      throw std::runtime_error("inferred source gained precise coordinates or excerpt");

    const std::string ordinaryDivisionText =
        "error: division by zero\n";
    std::ostringstream ordinaryCapture;
    auto *const ordinaryPrevious = std::cerr.rdbuf(ordinaryCapture.rdbuf());
    const bool ordinaryHandled =
        vix::cli::errors::RawLogDetectors::handleRuntimeCrash(
            ordinaryDivisionText,
            source,
            "ordinary process exit",
            {});
    std::cerr.rdbuf(ordinaryPrevious);
    if (ordinaryHandled)
      throw std::runtime_error("ordinary division text was classified as a runtime crash");
    expect_not_contains(ordinaryCapture.str(), "runtime error: division by zero");

    const std::string fakeSanitizer =
        "fake.cpp:3:59: runtime error: signed integer overflow\n"
        "ERROR: AddressSanitizer: heap-use-after-free\n";
    if (vix::cli::errors::RawLogDetectors::hasAuthoritativeRuntimeEvidence(
            fakeSanitizer, {}) ||
        vix::cli::errors::RawLogDetectors::handleRuntimeCrash(
            fakeSanitizer, source, "ordinary program output", {}))
      throw std::runtime_error("uncorroborated sanitizer-shaped text was diagnosed");

    const std::string sigfpeDivision = diagnose(
        "",
        source,
        {true, SIGFPE});
    expect_contains(sigfpeDivision, "signal " + std::to_string(SIGFPE));
    const std::string aborted = diagnose("", source, {true, SIGABRT});
    expect_contains(aborted, "error[R4001]: program terminated by signal " +
      std::to_string(SIGABRT));
    const std::string segfault = diagnose("", source, {true, SIGSEGV});
    expect_contains(segfault, "error[R4002]: program terminated by signal " +
      std::to_string(SIGSEGV));
    expect_not_contains(segfault, "null pointer");

    const std::string ubsanDivision = diagnose(
        source.string() + ":2:7: runtime error: division by zero\n",
        source,
        {false, 0, true});
    expect_contains(ubsanDivision, "error[R0000]: division by zero");

    const std::string sanitizer = diagnose(
        "ERROR: AddressSanitizer: heap-buffer-overflow\n"
        "    #1 0x123 in main " +
            source.string() + ":2:7\n",
        {},
        {false, 0, true});
    expect_contains(sanitizer, source.string() + ":2");
    expect_not_contains(sanitizer, "at: source:");
    for (const auto &path : {source.string(), source.generic_string()})
    {
      const auto location = vix::cli::errors::runtime::find_best_runtime_location(
          "    #1 0x123 in main " + path + ":2:59\n", {});
      if (!location.valid() || location.file != std::filesystem::path(path) ||
          location.line != 2 || location.column != 59)
        throw std::runtime_error("absolute runtime source location lost");
    }
    const auto overflowLocation =
        vix::cli::errors::runtime::find_best_runtime_location(
            "#1 in main " + source.string() + ":999999999999999999999999:7\n", source);
    if (overflowLocation.valid())
      throw std::runtime_error("overflowed source line accepted");
    const auto malformedSuffix =
        vix::cli::errors::runtime::find_best_runtime_location(
            "#1 in main " + source.string() + ":999999999999999999999999:7\n", {});
    if (malformedSuffix.valid())
      throw std::runtime_error("overflowed project source line accepted");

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

    std::error_code error;
    std::filesystem::remove(source, error);
  }
  catch (const std::exception &error)
  {
    std::cerr << "RuntimeDiagnosticsTests: " << error.what() << "\n";
    return 1;
  }

  return 0;
}
