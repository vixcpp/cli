/**
 *
 *  @file RuntimeRuleUtils.cpp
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
#include <vix/cli/errors/runtime/RuntimeRuleUtils.hpp>
#include <vix/env/Legacy.hpp>

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <limits>
#include <sstream>
#include <string>
#include <vector>
#include <algorithm>
#include <array>
#include <system_error>
#include <algorithm>
#include <cctype>
#include <filesystem>




namespace vix::cli::errors::runtime
{
  namespace
  {
    bool is_probably_text_file(
        const std::filesystem::path &path)
    {
      if (path.empty())
        return false;

      std::error_code error;

      if (!std::filesystem::is_regular_file(path, error) ||
          error)
      {
        return false;
      }

      std::ifstream input(path, std::ios::binary);
      if (!input)
        return false;

      std::array<char, 8192> sample{};

      input.read(
          sample.data(),
          static_cast<std::streamsize>(sample.size()));

      const std::size_t count =
          static_cast<std::size_t>(input.gcount());

      if (count == 0)
        return true;

      std::size_t suspiciousBytes = 0;

      for (std::size_t i = 0; i < count; ++i)
      {
        const unsigned char byte =
            static_cast<unsigned char>(sample[i]);

        /*
         * A NUL byte is a strong indication that this is an
         * executable, object file or another binary format.
         */
        if (byte == 0)
          return false;

        /*
         * Allow tabs, newlines and carriage returns. Count the
         * remaining ASCII control characters as suspicious.
         */
        if (byte < 0x09 ||
            (byte > 0x0D && byte < 0x20))
        {
          ++suspiciousBytes;
        }
      }

      /*
       * A normal source/configuration file should contain almost
       * no unsupported control characters.
       */
      return suspiciousBytes * 100 <= count * 2;
    }

    bool is_digit(char c) noexcept
    {
      return std::isdigit(static_cast<unsigned char>(c)) != 0;
    }

    std::optional<int> parse_positive_int(
        const std::string &text,
        std::size_t begin,
        std::size_t *endOut = nullptr)
    {
      if (begin >= text.size() || !is_digit(text[begin]))
        return std::nullopt;

      int value = 0;
      std::size_t i = begin;

      while (i < text.size() && is_digit(text[i]))
      {
        const int digit = text[i] - '0';
        if (value > (std::numeric_limits<int>::max() - digit) / 10)
          return std::nullopt;
        value = (value * 10) + digit;
        ++i;
      }

      if (endOut)
        *endOut = i;

      return value;
    }

    RuntimeLocation parse_location_at(
        const std::string &text,
        std::size_t pathStart,
        std::size_t pathEnd)
    {
      RuntimeLocation location{};

      if (pathStart >= pathEnd || pathEnd >= text.size())
        return location;

      if (text[pathEnd] != ':')
        return location;

      std::size_t afterLine = 0;
      const auto parsedLine = parse_positive_int(text, pathEnd + 1, &afterLine);
      if (!parsedLine)
        return location;

      int column = 0;

      if (afterLine < text.size() && text[afterLine] == ':')
      {
        std::size_t afterColumn = 0;
        const auto parsedColumn =
            parse_positive_int(text, afterLine + 1, &afterColumn);

        if (parsedColumn)
          column = *parsedColumn;
      }

      location.file = std::filesystem::path(
          text.substr(pathStart, pathEnd - pathStart));
      location.line = *parsedLine;
      location.column = column;

      return location;
    }

    RuntimeLocation find_location_from_exact_source(
        const std::string &line,
        const std::filesystem::path &sourceFile)
    {
      if (sourceFile.empty())
        return {};

      const std::string source = sourceFile.string();
      const std::size_t pos = line.find(source);

      if (pos == std::string::npos)
        return {};

      return parse_location_at(line, pos, pos + source.size());
    }

    RuntimeLocation find_location_from_filename(
        const std::string &line,
        const std::filesystem::path &sourceFile)
    {
      if (sourceFile.empty())
        return {};

      const std::string filename = sourceFile.filename().string();
      if (filename.empty())
        return {};

      const std::size_t filenamePos = line.find(filename);
      if (filenamePos == std::string::npos)
        return {};

      const std::size_t filenameEnd = filenamePos + filename.size();
      if (filenameEnd >= line.size() || line[filenameEnd] != ':')
        return {};

      std::size_t pathStart = filenamePos;

      while (pathStart > 0)
      {
        const char c = line[pathStart - 1];

        if (std::isspace(static_cast<unsigned char>(c)) != 0 ||
            c == '(' ||
            c == '[')
        {
          break;
        }

        --pathStart;
      }

      return parse_location_at(line, pathStart, filenameEnd);
    }

    bool is_system_source_path(
        const std::filesystem::path &path)
    {
      const std::string value =
          path.lexically_normal().generic_string();

      return value.rfind("/usr/include/", 0) == 0 ||
             value.rfind("/usr/lib/", 0) == 0 ||
             value.rfind("/usr/local/include/", 0) == 0 ||
             value.rfind("/usr/local/lib/", 0) == 0 ||
             value.rfind("/lib/", 0) == 0 ||
             value.rfind("/lib64/", 0) == 0 ||
             value.find("/libsanitizer/") != std::string::npos;
    }

    bool has_source_extension(
        const std::filesystem::path &path)
    {
      // Inspect the textual suffix, not Windows filesystem ADS semantics:
      // source.cpp:overflow:7 must not become a source file at line 7.
      const std::string spelling = path.generic_string();
      const auto dot = spelling.find_last_of('.');
      std::string extension = dot == std::string::npos
          ? std::string{} : spelling.substr(dot);

      std::transform(
          extension.begin(),
          extension.end(),
          extension.begin(),
          [](unsigned char character)
          {
            return static_cast<char>(
                std::tolower(character));
          });

      return extension == ".c" ||
             extension == ".cc" ||
             extension == ".cpp" ||
             extension == ".cxx" ||
             extension == ".h" ||
             extension == ".hh" ||
             extension == ".hpp" ||
             extension == ".hxx" ||
             extension == ".ipp" ||
             extension == ".inl";
    }

    RuntimeLocation find_location_from_absolute_source(
        const std::string &line)
    {
      for (std::size_t pathStart = 0; pathStart < line.size(); ++pathStart)
      {
        // Keep the drive prefix: searching only for '/' drops Windows paths.
        const bool drive = pathStart + 2 < line.size() &&
            std::isalpha(static_cast<unsigned char>(line[pathStart])) != 0 &&
            line[pathStart + 1] == ':' &&
            (line[pathStart + 2] == '/' || line[pathStart + 2] == '\\');
        const bool unc = pathStart + 1 < line.size() &&
            line[pathStart] == '\\' && line[pathStart + 1] == '\\';
        if (line[pathStart] != '/' && !drive && !unc)
          continue;
        std::size_t pathEnd =
            line.find(':', pathStart + (drive ? 2 : 0));

        while (pathEnd != std::string::npos)
        {
          RuntimeLocation location =
              parse_location_at(
                  line,
                  pathStart,
                  pathEnd);

          if (location.valid() &&
              location.file.is_absolute() &&
              has_source_extension(location.file) &&
              !is_system_source_path(location.file))
          {
            return location;
          }

          pathEnd =
              line.find(':', pathEnd + 1);
        }
      }

      return {};
    }
  } // namespace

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

  bool runtime_technical_details_enabled()
  {
    const char *level = vix::env::legacy::getenv("VIX_LOG_LEVEL");

    if (level == nullptr || *level == '\0')
      return false;

    std::string value(level);

    std::transform(
        value.begin(),
        value.end(),
        value.begin(),
        [](unsigned char character)
        {
          return static_cast<char>(std::tolower(character));
        });

    return value == "debug" || value == "trace";
  }

  std::string strip_line_comment(const std::string &line)
  {
    const std::size_t pos = line.find("//");
    if (pos == std::string::npos)
      return line;

    return line.substr(0, pos);
  }

  std::optional<std::vector<std::string>> read_file_lines(
      const std::filesystem::path &path)
  {
    if (!is_probably_text_file(path))
      return std::nullopt;

    std::ifstream ifs(path);
    if (!ifs)
      return std::nullopt;

    std::vector<std::string> lines;
    std::string line;

    std::size_t bytes = 0;
    char c;
    while (ifs.get(c))
    {
      if (++bytes > 1024 * 1024 || lines.size() >= 16384) return std::nullopt;
      if (c == '\n') { lines.push_back(std::move(line)); line.clear(); }
      else line.push_back(c);
    }
    if (ifs.bad()) return std::nullopt;
    if (!line.empty()) lines.push_back(std::move(line));

    return lines;
  }

  RuntimeLocation find_best_runtime_location(
      const std::string &log,
      const std::filesystem::path &sourceFile)
  {
    /*
     * A caller may provide a source file for standalone mode.
     *
     * Project mode normally provides no source file, so sanitizer
     * frames must also be able to identify their own source path.
     */
    std::filesystem::path fallbackSource =
        sourceFile;

    if (!fallbackSource.empty() && !has_source_extension(fallbackSource))
    {
      fallbackSource.clear();
    }

    std::istringstream input(log);
    std::string line;

    while (std::getline(input, line))
    {
      /*
       * Sanitizer stack frames begin with entries such as:
       *
       *   #1 ... /project/src/main.cpp:16
       */
      if (line.find('#') == std::string::npos &&
          line.find(": runtime error:") == std::string::npos)
        continue;

      RuntimeLocation location =
          find_location_from_exact_source(
              line,
              fallbackSource);

      if (location.valid())
        return location;

      location =
          find_location_from_filename(
              line,
              fallbackSource);

      if (location.valid())
        return location;

      /*
       * Project-mode runs do not have one predefined source file.
       * Extract the first existing non-system source file directly
       * from the sanitizer frame.
       */
      location =
          find_location_from_absolute_source(line);

      if (location.valid())
        return location;
    }

    return {};
  }

  RuntimeLocation find_best_runtime_location_or_source_hint(
      const std::string &log,
      const std::filesystem::path &sourceFile,
      const std::vector<std::string> &sourcePatterns)
  {
    RuntimeLocation location =
        find_best_runtime_location(log, sourceFile);

    if (location.valid())
      return location;

    if (sourceFile.empty() ||
        sourcePatterns.empty() ||
        !is_probably_text_file(sourceFile))
    {
      return {};
    }

    const auto lines = read_file_lines(sourceFile);
    if (!lines)
      return {};

    for (std::size_t i = 0; i < lines->size(); ++i)
    {
      const std::string cleanLine =
          strip_line_comment((*lines)[i]);

      for (const auto &pattern : sourcePatterns)
      {
        if (pattern.empty())
          continue;

        const std::size_t pos =
            cleanLine.find(pattern);

        if (pos == std::string::npos)
          continue;

        RuntimeLocation hinted{};
        hinted.file = sourceFile;
        hinted.inferred = true;
        hinted.line = static_cast<int>(i + 1);
        hinted.column = static_cast<int>(pos + 1);

        return hinted;
      }
    }

    return {};
  }

  diagnostics::Diagnostic make_runtime_diagnostic(
      std::string rule, std::string title, std::string description,
      const RuntimeLocation &location, std::vector<std::string> hints)
  {
    diagnostics::Diagnostic finding;
    finding.identity = "runtime.unrecognized";
    finding.domainCode = std::move(rule);
    finding.origin = "runtime interpreter";
    finding.basis = diagnostics::ClaimBasis::interpreted;
    finding.title = std::move(title);
    if (!description.empty()) finding.notes.push_back(std::move(description));
    for (auto &hint : hints)
      if (!hint.empty()) finding.helps.push_back(std::move(hint));
    if (location.valid())
    {
      diagnostics::SourceLocation source;
      source.file = location.file.string();
      source.basis = location.inferred ? diagnostics::ClaimBasis::inferred :
                                       diagnostics::ClaimBasis::backend_reported;
      if (!location.inferred)
      {
        source.line = static_cast<std::size_t>(location.line);
        if (location.column > 0) source.column = static_cast<std::size_t>(location.column);
      }
      else finding.notes.push_back("Source file inferred from an operation search; exact failure position is unknown.");
      finding.primary = std::move(source);
    }
    return finding;
  }
} // namespace vix::cli::errors::runtime
