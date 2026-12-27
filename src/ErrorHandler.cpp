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
#include <vix/cli/errors/RawLogDetectors.hpp>
#include <vix/cli/errors/RulesFactory.hpp>
#include <vix/cli/errors/build/BuildErrorDetectors.hpp>
#include <vix/cli/diagnostics/Catalog.hpp>
#include <vix/cli/diagnostics/Diagnostic.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>
#include <cstdlib>
#include <cctype>

#include <vix/cli/build/BuildStyle.hpp>


namespace
{
  namespace fs = std::filesystem;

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
    if (err.severity == "fatal error" &&
        err.message.rfind("C1083: Cannot open include file", 0) == 0)
      return true;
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

  bool compiler_reports_error_directive(
      const vix::cli::errors::CompilerError &err,
      const std::optional<std::string> &sourceLine)
  {
    if (err.severity != "error") return false;
    if (err.message.rfind("#error", 0) == 0) return true;
    if (!sourceLine) return false;
    const auto first = sourceLine->find_first_not_of(" \t");
    if (first == std::string::npos || sourceLine->compare(first, 6, "#error") != 0)
      return false;
    const auto afterDirective = first + 6;
    return afterDirective == sourceLine->size() ||
      sourceLine->at(afterDirective) == ' ' || sourceLine->at(afterDirective) == '\t';
  }

  std::string_view compiler_identity(
      const vix::cli::errors::CompilerError &err,
      bool confirmedMissingHeader, bool confirmedErrorDirective)
  {
    const auto &message = err.message;
    if (confirmedMissingHeader)
      return "compiler.missing_header";
    if (confirmedErrorDirective)
      return "compiler.preprocessor_error";
    if (err.severity == "warning")
    {
      if ((message.find("[-Wunused-") != std::string::npos ||
           message.find("[-Wunused]") != std::string::npos) &&
          (message.find("unused variable") != std::string::npos ||
           message.find("unused parameter") != std::string::npos ||
           message.find("defined but not used") != std::string::npos))
        return "compiler.unused_warning";
      return "compiler.unrecognized";
    }
    if (err.severity != "error" && err.severity != "fatal error")
      return "compiler.unrecognized";
    // MSVC diagnostic identifiers are stable evidence even when translated
    // message text differs. Retain the original identifier in the title.
    if (message.rfind("C2065:", 0) == 0) return "compiler.undeclared_name";
    if (message.rfind("C2143:", 0) == 0) return "compiler.syntax";
    if (message.rfind("C2338:", 0) == 0) return "compiler.static_assertion";
    if (message.rfind("C2660:", 0) == 0) return "compiler.no_matching_overload";
    if (message.rfind("C2668:", 0) == 0) return "compiler.ambiguous_overload";
    if (message.rfind("C2248:", 0) == 0) return "compiler.inaccessible_member";
    if (message.rfind("C2280:", 0) == 0) return "compiler.deleted_function";
    if (message.rfind("C3668:", 0) == 0) return "compiler.invalid_override";
    const auto related_reports = [&](std::string_view marker)
    {
      return std::any_of(err.relatedNotes.begin(), err.relatedNotes.end(),
          [&](const auto &note) { return note.message.find(marker) != std::string::npos; });
    };
    const bool instantiated = related_reports("In instantiation of") ||
        related_reports("in instantiation of") ||
        related_reports("In substitution of") ||
        related_reports("in substitution of");
    if (message.find("static assertion failed") != std::string::npos)
      return "compiler.static_assertion";
    if (message.find("assignment of read-only variable") != std::string::npos ||
        (message.find("cannot assign to variable") != std::string::npos &&
         message.find("const-qualified type") != std::string::npos))
      return "compiler.read_only_assignment";
    if (message.find("unknown type name") != std::string::npos ||
        message.find("does not name a type") != std::string::npos)
      return "compiler.invalid_type_name";
    if (message.find("redefinition of ") != std::string::npos)
      return "compiler.redefinition";
    if ((message.find("call of overloaded") != std::string::npos ||
         message.find("call to ") != std::string::npos) &&
        message.find("is ambiguous") != std::string::npos &&
        related_reports("candidate"))
      return "compiler.ambiguous_overload";
    if (message.find("private within this context") != std::string::npos ||
        message.find("protected within this context") != std::string::npos ||
        message.find("is a private member of") != std::string::npos ||
        message.find("is a protected member of") != std::string::npos)
      return "compiler.inaccessible_member";
    if (message.find("use of deleted function") != std::string::npos ||
        message.find("call to deleted function") != std::string::npos ||
        message.find("call to deleted constructor") != std::string::npos)
      return "compiler.deleted_function";
    if (message.find("marked") != std::string::npos &&
        message.find("override") != std::string::npos &&
        (message.find("does not override") != std::string::npos ||
         message.find("hides virtual member function") != std::string::npos))
      return "compiler.invalid_override";
    if ((message.find("request for member") != std::string::npos &&
         message.find("non-class type") != std::string::npos) ||
        (message.find("member reference base type") != std::string::npos &&
         message.find("not a structure or union") != std::string::npos))
      return "compiler.invalid_member_access";
    if ((message.find("no matching function for call") != std::string::npos ||
         message.find("no matching function") != std::string::npos) &&
        (related_reports("constraints not satisfied") ||
         related_reports("does not satisfy")))
      return "compiler.constraint_unsatisfied";
    if (message.find("type/value mismatch at argument") != std::string::npos ||
        message.find("template argument for non-type template parameter must be an expression") != std::string::npos ||
        message.find("template argument for template template parameter must be a class template") != std::string::npos)
      return "compiler.template_argument_kind";
    if ((message.find("need ") != std::string::npos &&
         message.find("typename") != std::string::npos &&
         message.find("dependent scope") != std::string::npos) ||
        message.find("missing 'typename' prior to dependent type name") != std::string::npos)
      return "compiler.dependent_typename_missing";
    if (instantiated &&
        (message.find("not a class, struct, or union type") != std::string::npos ||
         (message.find("cannot be used prior to '::'") != std::string::npos &&
          message.find("has no members") != std::string::npos) ||
         message.find("no type named ") != std::string::npos))
      return "compiler.dependent_member_type_invalid";
    if ((message.find("no matching function for call") != std::string::npos ||
         message.find("no matching function") != std::string::npos) &&
        (related_reports("substitution failure") ||
         related_reports("substitution failed") ||
         related_reports("deduction/substitution failed")))
      return "compiler.template_substitution_rejected";
    if (message.find("no matching function for call") != std::string::npos ||
        message.find("no matching function") != std::string::npos ||
        message.find("too few arguments to function") != std::string::npos ||
        message.find("too many arguments to function") != std::string::npos)
      return "compiler.no_matching_overload";
    if (message.find("cannot convert") != std::string::npos ||
        message.find("incompatible type") != std::string::npos ||
        message.find("invalid conversion") != std::string::npos ||
        message.find("narrowing conversion") != std::string::npos ||
        message.find("cannot be narrowed to") != std::string::npos ||
        (message.find("cannot initialize") != std::string::npos &&
         message.find("of type") != std::string::npos &&
         message.find("with") != std::string::npos))
      return "compiler.type_mismatch";
    if (message.find("was not declared in this scope") != std::string::npos ||
        message.find("use of undeclared identifier") != std::string::npos ||
        message.find("has not been declared") != std::string::npos)
      return "compiler.undeclared_name";
    if (message.find("expected primary-expression") != std::string::npos ||
        message.find("expected ‘}’") != std::string::npos ||
        message.find("expected '}'") != std::string::npos ||
        message.find("expected ‘)’") != std::string::npos ||
        message.find("expected ')'") != std::string::npos ||
        message == "expected statement" ||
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

  // GCC often reports an instantiation call without a source excerpt. Read
  // only the compiler-reported project file, and only when its metadata stays
  // unchanged throughout this bounded read. If it changes during the read,
  // keep the compiler location without pairing it with unstable source text.
  std::optional<std::string> stable_project_source_line(const fs::path &file,
                                                        int line)
  {
    if (line <= 0 || line > 100000) return std::nullopt;
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    if (ec || size > 4 * 1024 * 1024) return std::nullopt;
    const auto modified = fs::last_write_time(file, ec);
    if (ec) return std::nullopt;
    std::ifstream source(file);
    if (!source) return std::nullopt;
    std::string text;
    for (int current = 1; current <= line; ++current)
    {
      if (!std::getline(source, text)) return std::nullopt;
      if (text.size() > 4096) return std::nullopt;
    }
    if (!text.empty() && text.back() == '\r') text.pop_back();
    const auto sizeAfter = fs::file_size(file, ec);
    if (ec || sizeAfter != size || fs::last_write_time(file, ec) != modified || ec)
      return std::nullopt;
    return text;
  }

  bool inside_directory(const fs::path &file, const fs::path &directory)
  {
    if (file.empty() || directory.empty()) return false;
    std::error_code ec;
    const auto actualFile = fs::weakly_canonical(file, ec);
    if (ec) return false;
    const auto actualDirectory = fs::weakly_canonical(directory, ec);
    if (ec) return false;
    const auto relative = actualFile.lexically_relative(actualDirectory);
    return !relative.empty() && !relative.is_absolute() &&
      *relative.begin() != fs::path("..");
  }

  fs::path compiler_project_root(const fs::path &hint)
  {
    if (!hint.empty()) return hint;
    std::error_code ec;
    const auto invocation = fs::current_path(ec);
    if (ec) return {};
    for (auto cursor = invocation; !cursor.empty(); cursor = cursor.parent_path())
    {
      if (fs::is_regular_file(cursor / "vix.toml", ec) && !ec) return cursor;
      ec.clear();
      if (cursor == cursor.root_path()) break;
    }
    return invocation;
  }

  bool instantiation_call_note(std::string_view message)
  {
    return message.find("required from here") != std::string_view::npos ||
      message.find("requested here") != std::string_view::npos ||
      message.find("instantiated from") != std::string_view::npos;
  }

  // Only promote a compiler-reported instantiation call in the invocation
  // project when the reported error is outside that project. Keep the real
  // error site and every note as related evidence. This applies equally to
  // SDK, standard-library and other dependency headers.
  void prefer_verified_project_call(std::string_view log,
                                    const vix::cli::errors::CompilerError &err,
                                    vix::cli::diagnostics::Diagnostic &finding,
                                    const fs::path &root)
  {
    namespace d = vix::cli::diagnostics;
    if (finding.severity != d::Severity::error || !finding.primary ||
        finding.related.size() >= d::DiagnosticLimits{}.related) return;
    if (root.empty() || inside_directory(err.file, root)) return;

    const vix::cli::errors::CompilerRelatedNote *call = nullptr;
    for (const auto &note : err.relatedNotes)
    {
      if (note.line <= 0 || !instantiation_call_note(note.message) ||
          !inside_directory(note.file, root)) continue;
      std::error_code ec;
      if (!fs::is_regular_file(note.file, ec) || ec) continue;
      call = &note; // The outermost compiler call in the project wins.
    }
    if (!call) return;

    d::RelatedLocation original;
    original.location = *finding.primary;
    original.location.role = "compiler error site";
    original.message = "compiler reported error here";
    finding.related.insert(finding.related.begin(), std::move(original));

    vix::cli::errors::CompilerError callSite = err;
    callSite.file = call->file;
    callSite.line = call->line;
    callSite.column = call->column;
    d::SourceLocation location;
    location.file = call->file;
    location.line = static_cast<std::size_t>(call->line);
    if (call->column > 0) location.column = static_cast<std::size_t>(call->column);
    location.sourceLine = reported_source_line(log, callSite);
    if (!location.sourceLine)
    {
      location.sourceLine = stable_project_source_line(call->file, call->line);
      if (location.sourceLine) location.role = "project file snapshot";
    }
    location.byteColumnsVerified = location.sourceLine.has_value() &&
      std::all_of(location.sourceLine->begin(), location.sourceLine->end(),
        [](char byte) { const auto c = static_cast<unsigned char>(byte);
                       return c >= 32 && c <= 126; });
    finding.primary = std::move(location);
  }

  vix::cli::diagnostics::Diagnostic compiler_display(
      const vix::cli::diagnostics::Diagnostic &finding, bool verbose)
  {
    namespace d = vix::cli::diagnostics;
    if (verbose && finding.primary &&
        finding.primary->role == "project file snapshot")
    {
      d::Diagnostic display = finding;
      if (display.notes.size() < d::DiagnosticLimits{}.notes)
        display.notes.push_back(
          "Source excerpt was read from the project file after compilation; "
          "its metadata stayed stable during the read.");
      return display;
    }
    if (verbose || finding.related.empty() ||
        finding.related.front().location.role != "compiler error site")
      return finding;

    d::Diagnostic display = finding;
    std::vector<d::RelatedLocation> related;
    std::optional<d::RelatedLocation> context;
    for (std::size_t index = 1; index < finding.related.size(); ++index)
    {
      const auto &note = finding.related[index];
      if (note.message.find("In instantiation of") != std::string::npos ||
          note.message.find("in instantiation of") != std::string::npos)
      {
        if (!context)
        {
          context = note;
          // The original error site below already identifies the library
          // header; this context line is about the instantiated type.
          context->location.file.clear();
        }
      }
      else if (note.message.find("required from") == std::string::npos &&
               note.message.find("requested here") == std::string::npos)
        related.push_back(note);
    }
    display.related.clear();
    if (context) display.related.push_back(std::move(*context));
    display.related.push_back(finding.related.front());
    display.related.insert(display.related.end(), related.begin(), related.end());
    return display;
  }

  bool present_bounded_compiler_or_linker(std::string_view log, bool verbose,
                                         bool warningsOnly = false,
                                         const fs::path &projectRoot = {})
  {
    namespace d = vix::cli::diagnostics;
    using vix::cli::errors::ClangGccParser;
    vix::cli::errors::BoundedParseLimits limits;
    limits.includeWarnings = true;
    limits.includeRelatedNotes = true;
    const std::string boundedInput(log.substr(0, limits.inputBytes));
    auto parsed = ClangGccParser::parse_bounded(boundedInput, limits);
    const auto root = compiler_project_root(projectRoot);
    if (log.size() > limits.inputBytes) parsed.complete = false;
    d::DiagnosticBatch batch;
    bool hasError = false;
    for (const auto &err : parsed.errors)
    {
      if (warningsOnly && err.severity != "warning") continue;
      const auto sourceLine = reported_source_line(boundedInput, err);
      const bool confirmedMissingHeader =
          compiler_reports_missing_header(err, sourceLine);
      const bool confirmedErrorDirective =
          compiler_reports_error_directive(err, sourceLine);
      d::Diagnostic finding;
      finding.identity = compiler_identity(err, confirmedMissingHeader,
                                           confirmedErrorDirective);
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
      prefer_verified_project_call(boundedInput, err, finding, root);
      // Legacy interpretation rules remain available to their compatibility
      // callers, but cannot independently invent ordinary CLI help. The same
      // evidence-scoped catalog that assigns the identity owns its guidance.
      if (finding.identity != "compiler.unrecognized")
        if (const auto *entry = d::find_catalog_entry(finding.identity))
          finding.helps.emplace_back(entry->helpPolicy);
      if (finding.identity == "compiler.unrecognized" ||
          finding.identity == "compiler.deleted_function")
      {
        // The ownership-copy explanation has real GCC native, external and
        // direct-source parity evidence. Clang needs an explicit copy clue.
        // All other legacy suggestion matches remain compatibility-only.
        static const auto ownershipCopy = vix::cli::errors::makeUniquePtrCopyRule();
        if (ownershipCopy->match(err))
          finding.helps.push_back(ownershipCopy->suggestion(err));
      }
      if (!batch.add(std::move(finding))) break;
    }
    if ((warningsOnly || hasError) && !batch.findings.empty())
    {
      const std::size_t shown = batch.findings.size();
      if (!parsed.complete || !batch.complete)
        batch.findings[shown - 1].notes.push_back("Compiler diagnostics are incomplete; inspect the retained build log.");
      for (std::size_t i = 0; i < shown; ++i)
        d::present_diagnostic(compiler_display(batch.findings[i], verbose), d::Category::compiler,
                              std::cerr, {d::ColorMode::automatic, verbose});
      return true;
    }
    if (warningsOnly) return false;
    struct LinkerMarker { std::string_view text; bool unresolved; };
    constexpr LinkerMarker markers[] = {
      {"undefined reference to", true},
      {"undefined symbol:", true},
      {"error LNK2019: unresolved external symbol", true},
      {"error LNK2001: unresolved external symbol", true},
      {"multiple definition of", false},
      {"duplicate symbol", false},
      {"error LNK2005:", false},
    };
    std::size_t marker = std::string::npos;
    bool unresolved = false;
    for (const auto &candidate : markers)
    {
      const auto position = boundedInput.find(candidate.text);
      if (position != std::string::npos &&
          (marker == std::string::npos || position < marker))
      {
        marker = position;
        unresolved = candidate.unresolved;
      }
    }
    if (marker != std::string::npos)
    {
      const auto lineStart = boundedInput.rfind('\n', marker);
      const auto lineEnd = boundedInput.find('\n', marker);
      auto title = boundedInput.substr(lineStart == std::string::npos ? 0 : lineStart + 1,
        lineEnd == std::string::npos ? std::string::npos :
        lineEnd - (lineStart == std::string::npos ? 0 : lineStart + 1));
      d::Diagnostic finding;
      finding.identity = unresolved ?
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
                                                 bool verbose,
                                                 const fs::path &projectRoot)
  { return ::present_bounded_compiler_or_linker(buildLog, verbose, false, projectRoot); }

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

    if (printCompilerOrLinkerErrors(buildLog, verbose, sourceFile.parent_path())) return true;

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
