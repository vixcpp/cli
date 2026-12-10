/**
 *
 *  @file ErrorHandler.cpp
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
#include <vix/cli/ErrorHandler.hpp>
#include <vix/env/Legacy.hpp>

#include <vix/cli/errors/ClangGccParser.hpp>
#include <vix/cli/errors/CompilerError.hpp>
#include <vix/cli/errors/CompilerDiagnosticPresentation.hpp>
#include <vix/cli/errors/ErrorContext.hpp>
#include <vix/cli/errors/ErrorPipeline.hpp>
#include <vix/cli/errors/RawLogDetectors.hpp>
#include <vix/cli/errors/build/BuildErrorDetectors.hpp>
#include <vix/cli/diagnostics/Catalog.hpp>
#include <vix/cli/diagnostics/Diagnostic.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>

#include <algorithm>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
#include <cstdlib>
#include <cctype>

#include <vix/cli/build/BuildStyle.hpp>


namespace
{
  namespace fs = std::filesystem;

  std::string hint_for_compiler_error(
      const vix::cli::errors::CompilerError &err,
      bool confirmedMissingHeader)
  {
    const std::string &message = err.message;

    if (confirmedMissingHeader)
    {
      return "Check that the header exists and that its directory is listed in include_dirs, target_include_directories, or your compiler include paths.";
    }

    if (message.find("use of undeclared identifier 'std'") != std::string::npos)
    {
      return "Check that the name is declared and visible at this location.";
    }

    if (message.find("use of undeclared identifier") != std::string::npos)
    {
      return "Check the identifier's spelling, declaration, and scope.";
    }

    if (message.find("has not been declared") != std::string::npos ||
        message.find("was not declared in this scope") != std::string::npos)
    {
      return "Check the identifier's spelling, declaration, and scope.";
    }

    if (message.find("does not name a type") != std::string::npos)
    {
      return "Check that the type is declared and visible at this location.";
    }

    if (message.find("expected ';'") != std::string::npos)
    {
      return "Add the missing semicolon, often on the previous line.";
    }

    if (message.find("expected primary-expression") != std::string::npos)
    {
      return "Check the expression syntax near this location, especially missing operators, parentheses, or variables.";
    }

    if (message.find("no matching function for call to") != std::string::npos)
    {
      const bool isVixJson =
          message.find("vix::http::ResponseWrapper::json") != std::string::npos ||
          message.find("ResponseWrapper::json") != std::string::npos;

      if (isVixJson)
        return "Response::json() expects one JSON value, not key/value arguments.";

      return "Check argument types, overloads, const qualifiers, and references.";
    }

    if (message.find("undefined reference to") != std::string::npos)
    {
      return "A symbol is declared but not linked. Check missing .cpp files, libraries, or target_link_libraries.";
    }

    if (message.find("defined but not used") != std::string::npos)
    {
      return "Remove the unused function or mark it intentionally unused.";
    }

    return {};
  }

  bool handle_unrecognized_cli_option_as_script_runtime_args(
      std::string_view log)
  {
    const std::size_t pos =
        log.find("unrecognized command-line option");

    if (pos == std::string_view::npos)
      return false;

    std::string option;

    const std::size_t openQuote = log.find("‘", pos);
    std::size_t closeQuote = std::string_view::npos;

    if (openQuote != std::string_view::npos)
      closeQuote = log.find("’", openQuote + 1);

    if (openQuote != std::string_view::npos &&
        closeQuote != std::string_view::npos &&
        closeQuote > openQuote + 1)
    {
      option =
          std::string(log.substr(openQuote + 1, closeQuote - (openQuote + 1)));
    }

    if (option.size() < 3 || option.rfind("--", 0) != 0)
      return false;

    vix::cli::diagnostics::Diagnostic finding;
    finding.title = "runtime argument passed as compiler flag";
    finding.helps = {"use -- before runtime arguments in .cpp script mode",
      "vix run <file.cpp> -- " + option};
    vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::arguments, std::cerr);

    return true;
  }

  std::size_t line_start(std::string_view text, std::size_t pos)
  {
    if (pos == std::string_view::npos)
      return std::string_view::npos;

    while (pos > 0 && text[pos - 1] != '\n')
      --pos;

    return pos;
  }

  std::size_t find_first_error_anchor(std::string_view log)
  {
    static constexpr std::string_view anchors[] = {
        // Build-system failures
        "FAILED:",
        "ninja: build stopped:",
        "CMake Error",
        "make: ***",

        // Linker failures.
        //
        // These must be recognized before the log is trimmed. Otherwise a
        // GNU/Clang linker failure may be trimmed starting at the final
        // "collect2" or "clang: error" line, losing the actual missing symbols.
        "undefined reference to",
        "undefined symbol:",
        "Undefined symbols for architecture",
        "multiple definition of",
        "duplicate symbol:",

        // Linker frontends / drivers
        "ld: error:",
        "ld.lld: error:",
        "mold: error:",
        "collect2: error: ld returned",
        "clang: error: linker command failed",

        // Compiler failures
        "fatal error:",
        "error:",
    };

    std::size_t best = std::string_view::npos;

    for (const auto anchor : anchors)
    {
      const std::size_t pos = log.find(anchor);

      if (pos == std::string_view::npos)
        continue;

      std::size_t start = line_start(log, pos);

      if (start == std::string_view::npos)
        start = 0;

      if (best == std::string_view::npos || start < best)
        best = start;
    }

    if (best == std::string_view::npos)
    {
      const std::size_t pos = log.find(": error:");

      if (pos != std::string_view::npos)
      {
        const std::size_t start = line_start(log, pos);
        best = start == std::string_view::npos ? 0 : start;
      }
    }

    return best;
  }
  std::string trim_build_preamble(const std::string &log)
  {
    const std::string_view view(log);
    const std::size_t start = find_first_error_anchor(view);

    if (start == std::string_view::npos)
      return log;

    return std::string(view.substr(start));
  }

  bool compiler_reports_missing_header(
      const vix::cli::errors::CompilerError &err,
      const std::optional<std::string> &sourceLine)
  {
    if (err.severity != "fatal error" || !sourceLine)
      return false;
    const auto first = sourceLine->find_first_not_of(" \t");
    if (first == std::string::npos || sourceLine->compare(first, 8, "#include") != 0)
      return false;
    const auto afterDirective = first + 8;
    if (afterDirective < sourceLine->size() &&
        sourceLine->at(afterDirective) != ' ' &&
        sourceLine->at(afterDirective) != '\t' &&
        sourceLine->at(afterDirective) != '<' &&
        sourceLine->at(afterDirective) != '"')
      return false;
    const auto &message = err.message;
    return message.find("No such file or directory") != std::string::npos ||
           message.find("file not found") != std::string::npos;
  }

  std::string_view compiler_identity(
      const vix::cli::errors::CompilerError &err,
      bool confirmedMissingHeader)
  {
    const auto &message = err.message;
    if (confirmedMissingHeader)
      return "compiler.missing_header";
    if (message.find("no matching function for call") != std::string::npos ||
        message.find("no matching function") != std::string::npos)
      return "compiler.no_matching_overload";
    if (message.find("cannot convert") != std::string::npos ||
        message.find("incompatible type") != std::string::npos ||
        message.find("invalid conversion") != std::string::npos)
      return "compiler.type_mismatch";
    if (message.find("was not declared in this scope") != std::string::npos ||
        message.find("use of undeclared identifier") != std::string::npos ||
        message.find("has not been declared") != std::string::npos)
      return "compiler.undeclared_name";
    if (err.severity == "warning" &&
        message.find("defined but not used") != std::string::npos)
      return "compiler.unused_warning";
    if (message.find("expected primary-expression") != std::string::npos ||
        message.find("expected ';'") != std::string::npos ||
        message.find("expected ‘;’") != std::string::npos ||
        message.find("expected ',' or ';'") != std::string::npos ||
        message.find("expected ‘,’ or ‘;’") != std::string::npos)
      return "compiler.syntax";
    return "compiler.unrecognized";
  }

  std::optional<std::string> reported_source_line(std::string_view log,
                                                   const vix::cli::errors::CompilerError &err)
  {
    if (err.line <= 0 || err.column <= 0) return std::nullopt;
    const std::string prefix = err.file + ":" + std::to_string(err.line) + ":";
    const auto start = log.find(prefix);
    if (start == std::string_view::npos) return std::nullopt;
    const auto after = log.find('\n', start);
    if (after == std::string_view::npos) return std::nullopt;
    std::size_t cursor = after + 1;
    const std::string lineNumber = std::to_string(err.line);
    for (unsigned next = 0; next < 3 && cursor < log.size(); ++next)
    {
      const auto end = log.find('\n', cursor);
      const auto line = log.substr(cursor, end == std::string_view::npos ?
        log.size() - cursor : end - cursor);
      const auto first = line.find_first_not_of(' ');
      if (first != std::string_view::npos &&
          line.substr(first).starts_with(lineNumber + " | "))
      {
        auto excerpt = line.substr(first + lineNumber.size() + 3);
        if (excerpt.size() > 4096) return std::nullopt;
        return std::string(excerpt);
      }
      if (end == std::string_view::npos) break;
      cursor = end + 1;
    }
    return std::nullopt;
  }

  bool present_bounded_compiler_or_linker(std::string_view log, bool verbose,
                                         bool warningsOnly = false)
  {
    namespace d = vix::cli::diagnostics;
    using vix::cli::errors::ClangGccParser;
    vix::cli::errors::BoundedParseLimits limits;
    limits.includeWarnings = true;
    limits.includeRelatedNotes = true;
    const std::string boundedInput(log.substr(0, limits.inputBytes));
    auto parsed = ClangGccParser::parse_bounded(boundedInput, limits);
    if (log.size() > limits.inputBytes) parsed.complete = false;
    d::DiagnosticBatch batch;
    std::unordered_set<std::string> seen;
    bool hasError = false;
    for (const auto &err : parsed.errors)
    {
      if (warningsOnly && err.severity != "warning") continue;
      const std::string key = err.file + "|" + std::to_string(err.line) + "|" +
        std::to_string(err.column) + "|" + err.severity + "|" + err.message;
      if (!seen.insert(key).second) continue;
      const auto sourceLine = reported_source_line(boundedInput, err);
      const bool confirmedMissingHeader =
          compiler_reports_missing_header(err, sourceLine);
      d::Diagnostic finding;
      finding.identity = compiler_identity(err, confirmedMissingHeader);
      finding.domainCode = "CompilerError";
      finding.origin = "compiler";
      finding.basis = d::ClaimBasis::backend_reported;
      finding.severity = err.severity == "warning" ? d::Severity::warning : d::Severity::error;
      hasError = hasError || finding.severity == d::Severity::error;
      finding.title = err.message;
      d::SourceLocation loc;
      loc.file = err.file;
      if (err.line > 0) loc.line = static_cast<std::size_t>(err.line);
      if (err.column > 0) loc.column = static_cast<std::size_t>(err.column);
      if (err.endColumn > err.column && err.endColumn > 0)
        loc.endColumn = static_cast<std::size_t>(err.endColumn) + 1;
      loc.sourceLine = sourceLine;
      loc.byteColumnsVerified = loc.sourceLine.has_value() &&
        std::all_of(loc.sourceLine->begin(), loc.sourceLine->end(),
                    [](char byte) {
                      const auto c = static_cast<unsigned char>(byte);
                      return c >= 32 && c <= 126;
                    });
      finding.primary = std::move(loc);
      for (const auto &note : err.relatedNotes)
      {
        d::RelatedLocation related;
        related.location.file = note.file;
        if (note.line > 0) related.location.line = static_cast<std::size_t>(note.line);
        if (note.column > 0) related.location.column = static_cast<std::size_t>(note.column);
        related.location.role = "compiler note";
        related.message = note.message;
        finding.related.push_back(std::move(related));
      }
      static const vix::cli::errors::ErrorPipeline explanations;
      const bool missingFileMessage =
          err.message.find("No such file or directory") != std::string::npos ||
          err.message.find("file not found") != std::string::npos;
      auto hint = missingFileMessage && !confirmedMissingHeader ?
          std::string{} : explanations.suggestion(err);
      if (hint.empty()) hint = hint_for_compiler_error(err, confirmedMissingHeader);
      if (!hint.empty()) finding.helps.push_back(hint);
      if (!batch.add(std::move(finding))) break;
    }
    if ((warningsOnly || hasError) && !batch.findings.empty())
    {
      const std::size_t shown = batch.findings.size();
      if (!parsed.complete || !batch.complete)
        batch.findings[shown - 1].notes.push_back("Compiler diagnostics are incomplete; inspect the retained build log.");
      for (std::size_t i = 0; i < shown; ++i)
        d::present_diagnostic(batch.findings[i], d::Category::compiler,
                              std::cerr, {d::ColorMode::automatic, verbose});
      return true;
    }
    if (warningsOnly) return false;
    const auto unresolved = boundedInput.find("undefined reference to") != std::string::npos ?
      boundedInput.find("undefined reference to") :
      boundedInput.find("undefined symbol:");
    const auto duplicate = boundedInput.find("multiple definition of") != std::string::npos ?
      boundedInput.find("multiple definition of") :
      boundedInput.find("duplicate symbol");
    const auto marker = unresolved != std::string::npos ? unresolved : duplicate;
    if (marker != std::string::npos)
    {
      const auto lineStart = boundedInput.rfind('\n', marker);
      const auto lineEnd = boundedInput.find('\n', marker);
      auto title = boundedInput.substr(lineStart == std::string::npos ? 0 : lineStart + 1,
        lineEnd == std::string::npos ? std::string::npos :
        lineEnd - (lineStart == std::string::npos ? 0 : lineStart + 1));
      d::Diagnostic finding;
      finding.identity = unresolved != std::string::npos ?
        "linker.unresolved_symbol" : "linker.duplicate_symbol";
      finding.origin = "linker";
      finding.basis = d::ClaimBasis::backend_reported;
      finding.title = title.size() <= 4096 ? title :
        "linker diagnostic exceeds presentation limit";
      if (!parsed.complete || title.size() > 4096)
        finding.notes.push_back("Linker diagnostics are incomplete; inspect the retained build log.");
      d::present_diagnostic(finding, d::Category::linker, std::cerr,
                            {d::ColorMode::automatic, verbose});
      return true;
    }
    return false;
  }
} // namespace

namespace vix::cli
{
  bool ErrorHandler::printCompilerOrLinkerErrors(const std::string &buildLog,
                                                 bool verbose)
  { return ::present_bounded_compiler_or_linker(buildLog, verbose); }

  bool ErrorHandler::printCompilerWarnings(const std::string &buildLog,
                                            bool verbose)
  { return ::present_bounded_compiler_or_linker(buildLog, verbose, true); }

  bool ErrorHandler::printBuildErrors(
      const std::string &buildLog,
      const fs::path &sourceFile,
      const std::string &contextMessage)
  {
    return printBuildErrors(
        buildLog,
        sourceFile,
        contextMessage,
        false);
  }

  bool ErrorHandler::printBuildErrors(
      const std::string &buildLog,
      const fs::path &sourceFile,
      const std::string &contextMessage,
      bool verbose)
  {
    using namespace vix::cli::errors;

    if (printCompilerOrLinkerErrors(buildLog, verbose)) return true;

    const std::string cleanedLog = ::trim_build_preamble(buildLog.substr(0, 1024 * 1024));
    if (handle_unrecognized_cli_option_as_script_runtime_args(cleanedLog)) return true;
    if (RawLogDetectors::handleLinkerOrSanitizer(cleanedLog, sourceFile, contextMessage)) return true;
    if (vix::cli::errors::build::handleBuildErrors(cleanedLog)) return true;
    namespace d = vix::cli::diagnostics;
    d::Diagnostic finding;
    finding.identity = "build.unrecognized";
    finding.origin = "build backend";
    finding.title = contextMessage.empty() ? "Build failed" : contextMessage;
    finding.helps = {"run with --verbose to inspect the retained build output"};
    if (!cleanedLog.empty())
      finding.notes.push_back("uninterpreted backend output:\n" + cleanedLog.substr(0, 2048));
    if (buildLog.size() > 2048)
      finding.notes.push_back("Backend excerpt is incomplete; original evidence remains in the build log.");
    d::present_diagnostic(finding, d::Category::build, std::cerr);
    // A diagnostic was emitted. Returning false caused callers to render the
    // same failure again through their own generic fallback.
    return true;
  }
} // namespace vix::cli
