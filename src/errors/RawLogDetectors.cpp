/**
 *
 *  @file RawLogDetectors.cpp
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
#include <vix/cli/errors/RawLogDetectors.hpp>
#include <vix/cli/diagnostics/Diagnostic.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>
#include <vix/env/Legacy.hpp>
#include <vix/cli/errors/BuildFailureClassification.hpp>
#include <vix/cli/errors/CompilerError.hpp>
#include <vix/cli/errors/runtime/IRuntimeErrorRule.hpp>
#include <vix/cli/errors/runtime/RuntimeRuleUtils.hpp>

#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>



namespace vix::cli::errors
{
  namespace
  {
    char to_lower_ascii(unsigned char c) noexcept
    {
      return static_cast<char>(std::tolower(c));
    }

    bool icontains(std::string_view haystack, std::string_view needle) noexcept
    {
      if (needle.empty())
        return true;

      if (haystack.size() < needle.size())
        return false;

      for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i)
      {
        bool ok = true;

        for (std::size_t j = 0; j < needle.size(); ++j)
        {
          const unsigned char a = static_cast<unsigned char>(haystack[i + j]);
          const unsigned char b = static_cast<unsigned char>(needle[j]);

          if (to_lower_ascii(a) != to_lower_ascii(b))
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

    bool log_looks_sanitized(const std::string &log) noexcept
    {
      return icontains(log, "AddressSanitizer") ||
             icontains(log, "UndefinedBehaviorSanitizer") ||
             icontains(log, "LeakSanitizer") ||
             icontains(log, "ThreadSanitizer") ||
             icontains(log, "MemorySanitizer") ||
             (icontains(log, "==") && icontains(log, "==ABORTING"));
    }

    bool has_source_style_runtime_diagnostic(const std::string &log) noexcept
    {
      const std::string marker = "runtime error:";
      std::size_t search = 0;

      while (true)
      {
        const std::size_t markerPos = log.find(marker, search);
        if (markerPos == std::string::npos)
          return false;

        const std::size_t lineStart = log.rfind('\n', markerPos);
        const std::size_t prefixStart =
            lineStart == std::string::npos ? 0 : lineStart + 1;
        std::string_view prefix(
            log.data() + prefixStart,
            markerPos - prefixStart);

        while (!prefix.empty() &&
               std::isspace(static_cast<unsigned char>(prefix.back())) != 0)
        {
          prefix.remove_suffix(1);
        }

        if (!prefix.empty() && prefix.back() == ':')
          prefix.remove_suffix(1);

        const std::size_t columnSeparator = prefix.rfind(':');
        if (columnSeparator != std::string_view::npos)
        {
          const std::string_view column =
              prefix.substr(columnSeparator + 1);
          const std::string_view beforeColumn =
              prefix.substr(0, columnSeparator);
          const std::size_t lineSeparator = beforeColumn.rfind(':');

          if (lineSeparator != std::string_view::npos)
          {
            const std::string_view line =
                beforeColumn.substr(lineSeparator + 1);
            const bool lineIsNumeric =
                !line.empty() &&
                std::all_of(
                    line.begin(),
                    line.end(),
                    [](unsigned char character)
                    {
                      return std::isdigit(character) != 0;
                    });
            const bool columnIsNumeric =
                !column.empty() &&
                std::all_of(
                    column.begin(),
                    column.end(),
                    [](unsigned char character)
                    {
                      return std::isdigit(character) != 0;
                    });

            if (lineIsNumeric && columnIsNumeric)
              return true;
          }
        }

        search = markerPos + marker.size();
      }
    }

    bool has_recognized_sanitizer_runtime_diagnostic(
        const std::string &log) noexcept
    {
      return log_looks_sanitized(log) ||
             has_source_style_runtime_diagnostic(log);
    }

    bool has_authoritative_division_by_zero_evidence(
        const std::string &log,
        const RuntimeCrashEvidence &evidence) noexcept
    {
      if (evidence.terminatedBySignal && evidence.termSignal == SIGFPE)
        return true;

      if (!has_recognized_sanitizer_runtime_diagnostic(log))
        return false;

      return icontains(log, "division by zero") ||
             icontains(log, "divide by zero") ||
             icontains(log, "integer division by zero");
    }

    bool runtime_technical_details_enabled()
    {
      const char *level = vix::env::legacy::getenv("VIX_LOG_LEVEL");

      if (level == nullptr || *level == '\0')
        return false;

      std::string value(level);

      for (char &character : value)
      {
        character = static_cast<char>(
            std::tolower(
                static_cast<unsigned char>(character)));
      }

      return value == "debug" || value == "trace";
    }

    std::vector<std::string> split_lines(const std::string &text)
    {
      std::vector<std::string> lines;
      std::istringstream input(text);
      std::string line;

      while (std::getline(input, line))
        lines.push_back(line);

      return lines;
    }

    static std::optional<std::vector<std::string>> read_file_lines(const std::filesystem::path &path)
    { return runtime::read_file_lines(path); }


    std::string trim_linker_text(std::string text)
    {
      while (!text.empty() &&
             std::isspace(
                 static_cast<unsigned char>(text.front())) != 0)
      {
        text.erase(text.begin());
      }

      while (!text.empty() &&
             std::isspace(
                 static_cast<unsigned char>(text.back())) != 0)
      {
        text.pop_back();
      }

      return text;
    }

    std::string strip_linker_quotes(std::string text)
    {
      text = trim_linker_text(std::move(text));

      if (!text.empty() &&
          (text.front() == '`' ||
           text.front() == '\'' ||
           text.front() == '"'))
      {
        text.erase(text.begin());
      }

      while (!text.empty() &&
             (text.back() == '\'' ||
              text.back() == '`' ||
              text.back() == '"' ||
              text.back() == ':'))
      {
        text.pop_back();
      }

      return trim_linker_text(std::move(text));
    }

    std::optional<std::string>
    try_extract_undefined_symbol(
        const std::string &buildLog)
    {
      static constexpr std::string_view markers[] = {
          "undefined reference to",
          "undefined symbol:",
      };

      std::istringstream input(buildLog);
      std::string line;

      while (std::getline(input, line))
      {
        for (const std::string_view marker : markers)
        {
          const std::size_t pos =
              line.find(marker);

          if (pos == std::string::npos)
            continue;

          std::string symbol =
              line.substr(pos + marker.size());

          symbol =
              strip_linker_quotes(
                  std::move(symbol));

          if (!symbol.empty())
            return symbol;
        }
      }

      return std::nullopt;
    }

    std::string linker_symbol_search_name(
        const std::string &symbol)
    {
      std::string name = symbol;

      /*
       * vtable/typeinfo diagnostics do not map reliably to one
       * explicit source expression.
       */
      if (name.rfind("vtable for ", 0) == 0 ||
          name.rfind("typeinfo for ", 0) == 0 ||
          name.rfind("typeinfo name for ", 0) == 0)
      {
        return {};
      }

      const std::size_t signature =
          name.find('(');

      if (signature != std::string::npos)
        name.resize(signature);

      name = trim_linker_text(
          std::move(name));

      const std::size_t namespacePos =
          name.rfind("::");

      if (namespacePos != std::string::npos)
        name = name.substr(namespacePos + 2);

      return trim_linker_text(
          std::move(name));
    }

    std::optional<CompilerError>
    try_find_linker_symbol_location(
        const std::filesystem::path &sourceFile,
        const std::string &symbol)
    {
      if (sourceFile.empty())
        return std::nullopt;

      const std::string needle =
          linker_symbol_search_name(symbol);

      if (needle.empty())
        return std::nullopt;

      const auto lines =
          read_file_lines(sourceFile);

      if (!lines)
        return std::nullopt;

      std::optional<CompilerError> best;

      /*
       * Keep the last occurrence.
       *
       * In a small standalone script this usually prefers the call
       * over an earlier forward declaration:
       *
       *   int calculate_result(int);
       *   ...
       *   calculate_result(42);
       */
      for (std::size_t i = 0;
           i < lines->size();
           ++i)
      {
        const std::size_t pos =
            (*lines)[i].find(needle);

        if (pos == std::string::npos)
          continue;

        CompilerError location;
        location.file = sourceFile.string();
        location.line =
            static_cast<int>(i + 1);
        location.column =
            static_cast<int>(pos + 1);
        location.message =
            "symbol used here";

        best = std::move(location);
      }

      return best;
    }

    bool linker_technical_details_enabled()
    {
      const char *level =
          vix::env::legacy::getenv("VIX_LOG_LEVEL");

      if (level == nullptr || *level == '\0')
        return false;

      std::string value =
          trim_linker_text(level);

      for (char &character : value)
      {
        character =
            static_cast<char>(
                std::tolower(
                    static_cast<unsigned char>(
                        character)));
      }

      return value == "debug" ||
             value == "trace";
    }



    bool handleLinkerErrors(
        const std::string &rawLog,
        const std::filesystem::path &sourceFile)
    {
      const std::string buildLog = rawLog.substr(0, 1024 * 1024);
      const std::optional<std::string> symbol =
          try_extract_undefined_symbol(
              buildLog);

      bool hasLinkerFailure = false;

      std::istringstream input(buildLog);
      std::string line;

      while (std::getline(input, line))
      {
        if (line.find("ld returned") != std::string::npos ||
            line.find("collect2: error: ld returned") != std::string::npos ||
            line.find("clang: error: linker command failed") != std::string::npos ||
            line.find("ld.lld: error:") != std::string::npos ||
            line.find("mold: error:") != std::string::npos)
        {
          hasLinkerFailure = true;
        }
      }

      if (!symbol && !hasLinkerFailure)
        return false;

      diagnostics::Diagnostic finding;
      finding.identity = symbol ? "linker.unresolved_symbol" : "linker.unrecognized";
      finding.origin = "linker interpreter";
      finding.basis = diagnostics::ClaimBasis::interpreted;
      if (symbol)
      {
        const bool function = symbol->find('(') != std::string::npos;
        finding.title = function ? "function has no implementation" : "missing definition";
        finding.notes = {"The symbol `" + *symbol + "` is used by the program, but the linker could not find its compiled definition."};
        finding.helps = {function ? "add the function definition, or link the .cpp file or library that contains it" :
          "add the missing definition, or link the .cpp file or library that provides this symbol"};
        if (const auto candidate = try_find_linker_symbol_location(sourceFile, *symbol))
        {
          diagnostics::SourceLocation location;
          location.file = candidate->file;
          location.basis = diagnostics::ClaimBasis::inferred;
          finding.primary = std::move(location);
          finding.notes.push_back("Symbol found in this source file; the linker did not report an exact failure position.");
        }
      }
      else
      {
        finding.title = "linking failed";
        finding.notes = {"Compilation succeeded, but the final executable could not be created."};
        finding.helps = {"check that every required .cpp file and library is included in the build"};
      }
      if (rawLog.size() > buildLog.size()) finding.notes.push_back("Linker interpretation incomplete: input limit reached.");
      if (linker_technical_details_enabled()) finding.notes.push_back("linker log:\n" + buildLog.substr(0, 2048));
      diagnostics::present_diagnostic(finding, diagnostics::Category::linker, std::cerr);
      return true;
    }

    std::vector<std::unique_ptr<runtime::IRuntimeErrorRule>> make_runtime_rules()
    {
      std::vector<std::unique_ptr<runtime::IRuntimeErrorRule>> rules;

      rules.push_back(runtime::makeThreadJoinableRule());
      rules.push_back(runtime::makeDataRaceRule());
      rules.push_back(runtime::makeDeadlockRule());
      rules.push_back(runtime::makeConditionVariableMisuseRule());
      rules.push_back(runtime::makeMutexMisuseRule());
      rules.push_back(runtime::makeFuturePromiseRule());
      rules.push_back(runtime::makeThreadCreationFailureRule());
      rules.push_back(runtime::makeDetachedThreadLifetimeRule());
      rules.push_back(runtime::makeEmptyContainerFrontBackRule());
      rules.push_back(runtime::makeOutOfRangeAccessRule());
      rules.push_back(runtime::makeInvalidIteratorDereferenceRule());
      rules.push_back(runtime::makeIteratorInvalidationRule());
      rules.push_back(runtime::makeStringViewDanglingRuntimeRule());
      rules.push_back(runtime::makeSpanLifetimeRule());

      // Memory safety
      rules.push_back(runtime::makeDoubleFreeRule());
      rules.push_back(runtime::makeInvalidFreeRule());
      rules.push_back(runtime::makeUseAfterFreeRule());
      rules.push_back(runtime::makeMemoryLeakRule());
      rules.push_back(runtime::makeBufferOverflowRule());
      rules.push_back(runtime::makeStackOverflowRule());

      // Pointer / arithmetic / undefined behavior
      rules.push_back(runtime::makeNullPointerRule());
      rules.push_back(runtime::makeIntegerOverflowRule());
      rules.push_back(runtime::makeUninitializedMemoryRule());
      rules.push_back(runtime::makeMisalignedAccessRule());
      rules.push_back(runtime::makeBadVariantAccessRule());
      rules.push_back(runtime::makeInvalidCastRule());
      rules.push_back(runtime::makePureVirtualCallRule());

      // Filesystem / OS / I/O / network
      rules.push_back(runtime::makeResourceNotFoundRule());
      rules.push_back(runtime::makeFilesystemRuntimeRule());
      rules.push_back(runtime::makePermissionDeniedRule());
      rules.push_back(runtime::makeAddressAlreadyInUseRule());
      rules.push_back(runtime::makeBrokenPipeRule());
      rules.push_back(runtime::makeTimeoutRuntimeRule());

      // Data / config parsing
      rules.push_back(runtime::makeJsonParseRuntimeRule());
      rules.push_back(runtime::makeConfigParseRuntimeRule());

      // Generic exception fallback
      rules.push_back(runtime::makeUncaughtExceptionRuntimeRule());

      // Last-resort crash/abort fallbacks
      rules.push_back(runtime::makeSegfaultRule());
      rules.push_back(runtime::makeAbortRule());

      return rules;
    }

    bool handle_runtime_rules(
        const std::string &rawLog,
        const std::filesystem::path &sourceFile,
        const RuntimeCrashEvidence &evidence)
    {
      constexpr std::size_t inputLimit = 1024 * 1024;
      const std::string log = rawLog.substr(0, inputLimit);
      const auto present = [&](const runtime::IRuntimeErrorRule &rule) {
        auto finding = rule.interpret(log, sourceFile);
        if (rawLog.size() > inputLimit)
          finding.notes.push_back("Runtime interpretation is incomplete: input limit reached; consult original evidence.");
        if (runtime::runtime_technical_details_enabled())
          finding.notes.push_back("runtime log:\n" + log.substr(0, 2048) +
              (log.size() > 2048 ? "\n(excerpt incomplete)" : ""));
        diagnostics::present_diagnostic(finding, diagnostics::Category::runtime, std::cerr);
        return true;
      };
      if (has_authoritative_division_by_zero_evidence(log, evidence))
      {
        const auto divisionByZero = runtime::makeDivisionByZeroRule();

        if (evidence.terminatedBySignal && evidence.termSignal == SIGFPE)
          return present(*divisionByZero);

        if (divisionByZero->match(log, sourceFile))
          return present(*divisionByZero);
      }

      const auto rules = make_runtime_rules();

      for (const auto &rule : rules)
      {
        if (rule && rule->match(log, sourceFile))
          return present(*rule);
      }

      return false;
    }

    std::string trim_copy(std::string text)
    {
      while (!text.empty() &&
             std::isspace(static_cast<unsigned char>(text.front())) != 0)
      {
        text.erase(text.begin());
      }

      while (!text.empty() &&
             std::isspace(static_cast<unsigned char>(text.back())) != 0)
      {
        text.pop_back();
      }

      return text;
    }

    std::string strip_runtime_log_prefix(std::string line)
    {
      line = trim_copy(line);

      const std::size_t errorTag = line.find("[error]");
      if (errorTag != std::string::npos)
      {
        line = line.substr(errorTag + std::string("[error]").size());
        return trim_copy(line);
      }

      const std::size_t errorColon = line.find("error:");
      if (errorColon != std::string::npos)
      {
        line = line.substr(errorColon + std::string("error:").size());
        return trim_copy(line);
      }

      return line;
    }

    std::optional<std::string> extract_best_runtime_error_line(
        const std::string &runtimeLog)
    {
      const auto lines = split_lines(runtimeLog);

      for (const auto &rawLine : lines)
      {
        if (icontains(rawLine, "[error]"))
        {
          const std::string line = strip_runtime_log_prefix(rawLine);

          if (!line.empty())
            return line;
        }
      }

      for (const auto &rawLine : lines)
      {
        if (icontains(rawLine, "error:") ||
            icontains(rawLine, "failed") ||
            icontains(rawLine, "not found") ||
            icontains(rawLine, "cannot open") ||
            icontains(rawLine, "could not open"))
        {
          const std::string line = strip_runtime_log_prefix(rawLine);

          if (!line.empty())
            return line;
        }
      }

      return std::nullopt;
    }

    std::string simplify_runtime_error_title(std::string text)
    {
      text = trim_copy(text);

      if (text.empty())
        return "program reported an error";

      if (icontains(text, "asset file not found"))
        return "asset file not found";

      if (icontains(text, "file not found"))
        return "file not found";

      if (icontains(text, "no such file or directory"))
        return "file not found";

      if (icontains(text, "permission denied"))
        return "permission denied";

      if (icontains(text, "failed to load scene"))
        return "failed to load scene";

      if (icontains(text, "load failed"))
        return text;

      if (icontains(text, "failed"))
        return text;

      return text;
    }

    std::string choose_generic_runtime_hint(
        const std::string &runtimeLog,
        const std::string &title)
    {
      if (icontains(title, "asset") ||
          icontains(title, "file not found") ||
          icontains(runtimeLog, "asset file not found") ||
          icontains(runtimeLog, "no such file or directory"))
      {
        return "check the file path, working directory, or required runtime assets";
      }

      if (icontains(title, "permission denied") ||
          icontains(runtimeLog, "permission denied"))
      {
        return "check file permissions and whether the process can access the resource";
      }

      if (icontains(title, "failed to load") ||
          icontains(title, "load failed"))
      {
        return "check the resource path, configuration, and initialization order";
      }

      if (log_looks_sanitized(runtimeLog) ||
          icontains(runtimeLog, "SIGSEGV") ||
          icontains(runtimeLog, "SIGABRT") ||
          icontains(runtimeLog, "Segmentation fault") ||
          icontains(runtimeLog, "Aborted") ||
          icontains(runtimeLog, "terminate called"))
      {
        return "inspect the runtime log or rerun with --san when possible";
      }

      return "inspect the error lines in the runtime log";
    }

    bool handleGenericRuntimeFallback(const std::string &rawLog,
        const std::filesystem::path &sourceFile)
    {
      (void)sourceFile;
      const std::string runtimeLog = rawLog.substr(0, 1024 * 1024);
      const auto extracted = extract_best_runtime_error_line(runtimeLog);
      diagnostics::Diagnostic finding;
      finding.identity = "runtime.unrecognized";
      finding.origin = "runtime fallback";
      finding.basis = diagnostics::ClaimBasis::interpreted;
      finding.title = simplify_runtime_error_title(extracted.value_or("program reported an error"));
      finding.helps = {choose_generic_runtime_hint(runtimeLog, finding.title)};
      if (rawLog.size() > runtimeLog.size()) finding.notes.push_back("Runtime interpretation incomplete: input limit reached.");
      if (runtime_technical_details_enabled()) finding.notes.push_back("runtime log:\n" + runtimeLog.substr(0, 2048));
      diagnostics::present_diagnostic(finding, diagnostics::Category::runtime, std::cerr);
      return true;
    }

    bool handle_runtime_anything(
        const std::string &log,
        const std::filesystem::path &sourceFile,
        const RuntimeCrashEvidence &evidence)
    {
      if (handle_runtime_rules(log, sourceFile, evidence))
        return true;

      return handleGenericRuntimeFallback(log, sourceFile);
    }

  } // namespace

  bool RawLogDetectors::hasAuthoritativeRuntimeEvidence(
      const std::string &runtimeLog,
      const RuntimeCrashEvidence &evidence)
  {
    (void)runtimeLog;
    return evidence.terminatedBySignal || evidence.corroboratedReport;
  }

  bool RawLogDetectors::handleKnownRunFailure(
      const std::string &log,
      const std::filesystem::path &ctx)
  {
    const RuntimeCrashEvidence evidence{};

    if (!hasAuthoritativeRuntimeEvidence(log, evidence))
      return false;

    return handle_runtime_anything(log, ctx, evidence);
  }

  bool RawLogDetectors::handleRuntimeCrash(
      const std::string &runtimeLog,
      const std::filesystem::path &sourceFile,
      [[maybe_unused]] const std::string &contextMessage,
      const RuntimeCrashEvidence &evidence)
  {
    if (!hasAuthoritativeRuntimeEvidence(runtimeLog, evidence))
      return false;
    if (evidence.corroboratedReport)
      return handle_runtime_anything(runtimeLog, sourceFile, evidence);
    (void)runtimeLog;
    (void)sourceFile;
    diagnostics::Diagnostic finding;
    finding.identity = evidence.termSignal == SIGABRT ? "runtime.program_aborted" :
      evidence.termSignal == SIGSEGV ? "runtime.segmentation_fault" :
      "runtime.unrecognized";
    finding.origin = "process";
    finding.basis = diagnostics::ClaimBasis::observed;
    finding.title = "program terminated by signal " + std::to_string(evidence.termSignal);
    diagnostics::present_diagnostic(finding, diagnostics::Category::runtime,
                                    std::cerr);
    return true;
  }

  bool RawLogDetectors::handleLinkerOrSanitizer(
      const std::string &buildLog,
      const std::filesystem::path &sourceFile,
      [[maybe_unused]] const std::string &contextMessage)
  {
    // A failed incremental Ninja invocation can still contain a stale linker
    // line. A source-location compiler diagnostic is stronger evidence and
    // must not be presented as a link failure.
    if (contains_source_compiler_diagnostic(buildLog))
      return false;

    if (handleLinkerErrors(buildLog, sourceFile))
      return true;

    const bool looksRuntime =
        icontains(buildLog, "AddressSanitizer") ||
        icontains(buildLog, "UndefinedBehaviorSanitizer") ||
        icontains(buildLog, "LeakSanitizer") ||
        icontains(buildLog, "ThreadSanitizer") ||
        icontains(buildLog, "MemorySanitizer") ||
        icontains(buildLog, "runtime error:") ||
        icontains(buildLog, "Segmentation fault") ||
        icontains(buildLog, "SIGSEGV") ||
        icontains(buildLog, "SIGABRT") ||
        icontains(buildLog, "Aborted") ||
        icontains(buildLog, "terminate called after") ||
        icontains(buildLog, "what():");

    if (looksRuntime &&
        hasAuthoritativeRuntimeEvidence(buildLog, {}))
    {
      return handle_runtime_anything(buildLog, sourceFile, {});
    }

    return false;
  }
} // namespace vix::cli::errors
