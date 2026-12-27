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
#include <vix/diagnostics/LinkerAnalysis.hpp>
#include <vix/diagnostics/RuntimeAnalysis.hpp>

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
    // Source access is a frontend policy. Only the explicitly supplied source
    // is read, with bounded text retention, for optional linker presentation.
    std::optional<std::vector<std::string>> read_file_lines(const std::filesystem::path &path)
    {
      std::ifstream input(path, std::ios::binary);
      if (!input) return std::nullopt;
      std::vector<std::string> lines;
      std::string line;
      std::size_t bytes = 0;
      char c;
      while (input.get(c))
      {
        if (++bytes > 1024 * 1024 || lines.size() >= 16384 || c == '\0') return std::nullopt;
        if (c == '\n') { lines.push_back(std::move(line)); line.clear(); }
        else line += c;
      }
      if (input.bad()) return std::nullopt;
      if (!line.empty()) lines.push_back(std::move(line));
      return lines;
    }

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
      auto analysis = vix::diagnostics::analyze_linker_output(buildLog);
      if (analysis.findings.empty())
        return false;

      diagnostics::Diagnostic finding = std::move(analysis.findings.front());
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

  } // namespace

  bool RawLogDetectors::hasAuthoritativeRuntimeEvidence(
      const std::string &runtimeLog,
      const RuntimeCrashEvidence &evidence)
  {
    (void)runtimeLog;
    return evidence.terminatedBySignal;
  }

  bool RawLogDetectors::handleKnownRunFailure(
      const std::string &log,
      const std::filesystem::path &ctx)
  {
    (void)log;
    (void)ctx;
    // A nonzero return and arbitrary text do not establish a specific fault.
    return false;
  }

  bool RawLogDetectors::handleRuntimeCrash(
      const std::string &runtimeLog,
      const std::filesystem::path &sourceFile,
      [[maybe_unused]] const std::string &contextMessage,
      const RuntimeCrashEvidence &evidence)
  {
    if (!hasAuthoritativeRuntimeEvidence(runtimeLog, evidence))
      return false;
    (void)runtimeLog;
    (void)sourceFile;
    vix::diagnostics::RuntimeEvidence processEvidence;
    if (evidence.terminatedBySignal)
      processEvidence.terminationSignal = evidence.termSignal;
    auto analyzed = vix::diagnostics::analyze_runtime_evidence(processEvidence);
    if (analyzed.findings.empty()) return false;
    diagnostics::present_diagnostic(analyzed.findings.front(), diagnostics::Category::runtime,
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

    return false;
  }
} // namespace vix::cli::errors
