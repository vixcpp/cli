#include <vix/cli/diagnostics/Presentation.hpp>
#include <vix/cli/Style.hpp>

#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace vix::cli::diagnostics
{
  namespace
  {
    namespace fs = std::filesystem;

    void structure(std::ostream &sink, const char *value, const char *accent,
                   bool color)
    {
      if (color) sink << accent;
      sink << value;
      if (color) sink << style::RESET;
    }

    fs::path display_root()
    {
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

    std::string display_file(const std::string &file, const fs::path &root,
                             bool verbose)
    {
      if (verbose || root.empty() || file.empty()) return file;
      const fs::path source(file);
      if (!source.is_absolute()) return file;
      // Only shorten a file whose actual identity stays inside the invocation
      // project. Canonicalizing both sides also handles symlinked project roots.
      std::error_code ec;
      const auto actualRoot = fs::weakly_canonical(root, ec);
      if (ec) return file;
      const auto actualFile = fs::weakly_canonical(source, ec);
      if (ec) return file;
      const auto relative = actualFile.lexically_relative(actualRoot);
      if (relative.empty() || relative.is_absolute() ||
          *relative.begin() == fs::path("..")) return file;
      return relative.generic_string();
    }
    bool terminal_supports_color(std::ostream &sink) noexcept
    {
#ifdef _WIN32
      if (!style::color_enabled(sink) || &sink != &std::cerr) return false;
      DWORD mode = 0;
      const HANDLE handle = GetStdHandle(STD_ERROR_HANDLE);
      return handle != INVALID_HANDLE_VALUE && GetConsoleMode(handle, &mode) &&
        (mode & ENABLE_VIRTUAL_TERMINAL_PROCESSING) != 0;
#else
      return style::color_enabled(sink);
#endif
    }

    const char *severity_name(Severity severity) noexcept
    {
      switch (severity)
      {
      case Severity::error: return "error";
      case Severity::warning: return "warning";
      case Severity::note: return "note";
      }
      return "error";
    }

    bool can_mark(const SourceLocation &loc) noexcept
    {
      if (!loc.line || !loc.column || !loc.sourceLine || !loc.byteColumnsVerified ||
          loc.basis == ClaimBasis::inferred || *loc.column == 0 ||
          *loc.column > loc.sourceLine->size() + 1) return false;
      if (loc.endColumn && (*loc.endColumn <= *loc.column ||
                            *loc.endColumn > loc.sourceLine->size() + 1)) return false;
      for (char byte : *loc.sourceLine)
      {
        const auto c = static_cast<unsigned char>(byte);
        if (c < 32 || c > 126) return false; // tabs/Unicode need explicit width handling
      }
      return true;
    }

    void print_atom(std::ostream &sink, const std::string &text)
    {
      for (char byte : text)
      {
        const auto c = static_cast<unsigned char>(byte);
        if (c == 27) sink << "\\x1b";
        else if (c == '\r') sink << "\\r";
        else if (c == '\n') sink << "\\n";
        else if (c == '\t') sink << "\\t";
        else if (c < 32 || c == 127) sink << '?';
        else sink << static_cast<char>(c);
      }
    }

    void print_multiline(std::ostream &sink, const std::string &text,
                         const char *continuation)
    {
      std::size_t begin = 0;
      while (true)
      {
        const auto end = text.find('\n', begin);
        const auto length = end == std::string::npos ? text.size() - begin : end - begin;
        print_atom(sink, text.substr(begin, length));
        if (end == std::string::npos) break;
        sink << '\n' << continuation;
        begin = end + 1;
      }
    }

    void print_location(std::ostream &sink, const SourceLocation &loc,
                        bool frame, bool color, const char *underline,
                        const fs::path &root, bool verbose)
    {
      if (loc.file.empty()) return;
      sink << "  "; structure(sink, "-->", style::PROGRESS, color); sink << ' ';
      print_atom(sink, display_file(loc.file, root, verbose));
      if (loc.line)
      {
        sink << ':' << *loc.line;
        if (loc.column) sink << ':' << *loc.column;
      }
      sink << '\n';
      if (!frame || !loc.line || !loc.sourceLine || loc.basis == ClaimBasis::inferred ||
          loc.sourceLine->find_first_of("\r\n\033") != std::string::npos) return;
      const auto width = std::to_string(*loc.line).size();
      sink << std::string(width + 1, ' ');
      structure(sink, "|", style::PROGRESS, color); sink << '\n';
      if (color) sink << style::PROGRESS;
      sink << std::setw(static_cast<int>(width)) << *loc.line;
      if (color) sink << style::RESET;
      sink << ' '; structure(sink, "|", style::PROGRESS, color); sink << ' ';
      print_atom(sink, *loc.sourceLine);
      sink << '\n';
      if (can_mark(loc))
      {
        const auto markWidth = loc.endColumn ? *loc.endColumn - *loc.column : 1;
        sink << std::string(width + 1, ' ');
        structure(sink, "|", style::PROGRESS, color);
        sink << ' ' << std::string(*loc.column - 1, ' ');
        if (color) sink << underline;
        sink << '^' << std::string(markWidth - 1, '~');
        if (color) sink << style::RESET;
        if (!loc.inlineLabel.empty())
        {
          sink << "  ";
          print_multiline(sink, loc.inlineLabel,
                          std::string(width + *loc.column + markWidth + 4, ' ').c_str());
        }
        sink << '\n';
      }
    }
  }

  void present_diagnostic(const Diagnostic &d, Category category,
                          std::ostream &sink, PresentationOptions options)
  {
    if (!within_limits(d))
    {
      sink << "error[" << fallback_entry(category).code
           << "]: diagnostic data exceeded presentation limits; consult retained evidence\n";
      return;
    }
    const auto *known = find_catalog_entry(d.identity);
    const auto &entry = known && known->category == category ? *known : fallback_entry(category);
#ifdef _WIN32
    char value{};
    SetLastError(ERROR_SUCCESS);
    const bool noColor = GetEnvironmentVariableA("NO_COLOR", &value, 1) != 0 ||
      GetLastError() != ERROR_ENVVAR_NOT_FOUND;
#else
    const bool noColor = std::getenv("NO_COLOR") != nullptr;
#endif
    const bool color = !noColor && (options.color == ColorMode::always ||
      (options.color == ColorMode::automatic && terminal_supports_color(sink)));
    const char *accent = d.severity == Severity::warning ? style::WARNING :
      d.severity == Severity::note ? style::ACCENT : style::ERROR_TEXT;
    if (color) sink << accent;
    sink << severity_name(d.severity) << '[' << entry.code << ']';
    if (color) sink << style::RESET;
    sink << ": ";
    const auto headingWidth = std::string(severity_name(d.severity)).size() + entry.code.size() + 4;
    print_multiline(sink, d.title, std::string(headingWidth, ' ').c_str());
    sink << '\n';
    const auto root = d.primary || !d.related.empty() ? display_root() : fs::path{};
    if (d.primary) print_location(sink, *d.primary, true, color, accent, root, options.verbose);
    for (const auto &related : d.related)
    {
      const bool compilerNote = related.location.role == "compiler note";
      sink << "  ";
      if (compilerNote) structure(sink, "= note:", style::PROGRESS, color);
      else
      {
        if (color) sink << style::PROGRESS;
        sink << "= related";
        if (!related.location.role.empty())
        { sink << " ("; print_atom(sink, related.location.role); sink << ')'; }
        if (!related.message.empty() && related.message != related.location.role)
          sink << ':';
        if (color) sink << style::RESET;
      }
      if (!related.message.empty() && related.message != related.location.role)
      {
        sink << ' ';
        const auto prefixWidth = compilerNote ? std::size_t{10} : std::size_t{13} +
          (related.location.role.empty() ? 0 : related.location.role.size() + 3);
        print_multiline(sink, related.message, std::string(prefixWidth, ' ').c_str());
      }
      sink << '\n';
      if (options.verbose && compilerNote) sink << "  = provenance: compiler note\n";
      const bool duplicateFileOnly = !options.verbose && compilerNote && d.primary &&
        related.location.file == d.primary->file && !related.location.line &&
        !related.location.column && !related.location.sourceLine;
      if (!duplicateFileOnly)
        print_location(sink, related.location, true, color, style::PROGRESS, root, options.verbose);
    }
    for (const auto &note : d.notes)
    {
      sink << "  "; structure(sink, "= note:", style::PROGRESS, color);
      sink << ' '; print_multiline(sink, note, "          "); sink << '\n';
    }
    for (const auto &help : d.helps)
    {
      sink << "  "; structure(sink, "= help:", style::ACCENT, color);
      sink << ' '; print_multiline(sink, help, "          "); sink << '\n';
    }
    if (options.verbose)
    {
      if (!d.origin.empty())
      { sink << "  = origin: "; print_atom(sink, d.origin); sink << '\n'; }
      if (!d.domainCode.empty())
      { sink << "  = issue: "; print_atom(sink, d.domainCode); sink << '\n'; }
      const char *basis = d.basis == ClaimBasis::observed ? "observed" :
        d.basis == ClaimBasis::backend_reported ? "backend-reported" :
        d.basis == ClaimBasis::interpreted ? "interpreted" : "inferred";
      sink << "  = basis: " << basis << '\n';
      for (const auto &evidence : d.evidence)
      {
        sink << "  = evidence: "; print_atom(sink, evidence.source);
        sink << " @" << evidence.offset
             << " +" << evidence.retainedBytes
             << (evidence.complete ? "" : " (incomplete)") << '\n';
      }
    }
  }
} // namespace vix::cli::diagnostics
