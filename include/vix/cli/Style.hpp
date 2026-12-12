/**
 *
 *  @file Style.hpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 */
#ifndef VIX_CLI_STYLE_HPP
#define VIX_CLI_STYLE_HPP

#include <iostream>
#include <string>
#include <initializer_list>
#include <cstdlib>
#include <string_view>
#include <vix/cli/diagnostics/Presentation.hpp>

#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace vix::cli::style
{
  // ANSI (Linux/macOS/WSL).  Keep semantic text readable on both dark and
  // light themes: required information uses the terminal default foreground
  // unless its meaning needs a strong accent.  In particular, do not use
  // bright-black (90) for paths, code, labels, or actionable guidance.
  inline constexpr const char *RESET = "\033[0m";
  inline constexpr const char *BOLD = "\033[1m";
  inline constexpr const char *UNDERLINE = "\033[4m";
  // Do not name this ERROR: Windows headers define ERROR as a macro.
  inline constexpr const char *ERROR_TEXT = "\033[1;91m";
  inline constexpr const char *WARNING = "\033[1;93m";
  inline constexpr const char *SUCCESS = "\033[1;92m";
  inline constexpr const char *PROGRESS = "\033[1;94m";
  inline constexpr const char *ACCENT = "\033[1;96m";
  inline constexpr const char *MUTED = RESET;
  inline constexpr const char *PATH = ACCENT;
  inline constexpr const char *CODE = RESET;
  inline constexpr const char *LINE_NUMBER = RESET;
  inline constexpr const char *LABEL = RESET;

  // Compatibility aliases for existing callers.  New diagnostic code should
  // prefer the semantic names above.
  inline constexpr const char *RED = ERROR_TEXT;
  inline constexpr const char *GREEN = SUCCESS;
  inline constexpr const char *YELLOW = WARNING;
  inline constexpr const char *CYAN = ACCENT;
  inline constexpr const char *GRAY = MUTED;
  inline constexpr const char *MAGENTA = "\033[1;95m";
  inline constexpr const char *PAD = "  ";

  enum class MessageKind { success, progress, warning, error, note, help };

  inline bool color_enabled(const std::ostream &out) noexcept
  {
#ifdef _WIN32
    char *no_color = nullptr;
    std::size_t no_color_size = 0;
    const auto env_status = _dupenv_s(&no_color, &no_color_size, "NO_COLOR");
    const bool no_color_set = env_status == 0 && no_color != nullptr;
    std::free(no_color);
    if (no_color_set) return false;
    if (&out == &std::cout) return _isatty(_fileno(stdout)) != 0;
    if (&out == &std::cerr) return _isatty(_fileno(stderr)) != 0;
#else
    if (std::getenv("NO_COLOR") != nullptr) return false;
    if (&out == &std::cout) return ::isatty(STDOUT_FILENO) != 0;
    if (&out == &std::cerr) return ::isatty(STDERR_FILENO) != 0;
#endif
    return false;
  }

  inline void message(std::ostream &out, MessageKind kind, std::string_view value)
  {
    const char *color = nullptr;
    switch (kind)
    {
    case MessageKind::success: color = SUCCESS; break;
    case MessageKind::progress: color = PROGRESS; break;
    case MessageKind::warning: color = WARNING; break;
    case MessageKind::error: color = ERROR_TEXT; break;
    case MessageKind::note: color = "\033[2m"; break;
    case MessageKind::help: color = ACCENT; break;
    }
    const auto split = value.find(' ');
    if (color_enabled(out) && !value.empty()) out << color;
    out << value.substr(0, split);
    if (color_enabled(out) && !value.empty()) out << RESET;
    if (split != std::string_view::npos) out << value.substr(split);
    out << '\n';
  }

  // Compatibility for string-only operational callers. Structured issues use
  // their domain adapters; this entry has no independent formatting policy.
  inline void error(const std::string &msg,
                    diagnostics::Category category = diagnostics::Category::runtime,
                    std::ostream &sink = std::cerr,
                    std::initializer_list<std::string> helps = {})
  {
    diagnostics::Diagnostic finding;
    finding.origin = "CLI operation";
    finding.title = msg;
    finding.helps.assign(helps.begin(), helps.end());
    diagnostics::present_diagnostic(finding, category, sink);
  }

  inline void success(const std::string &msg)
  {
    message(std::cout, MessageKind::success, msg);
  }

  inline void info(std::ostream &out, const std::string &msg)
  {
    message(out, MessageKind::progress, msg);
  }

  inline void info(const std::string &msg)
  {
    info(std::cout, msg);
  }

  inline void hint(const std::string &msg)
  {
    message(std::cout, MessageKind::warning, msg);
  }

  inline void step(const std::string &msg)
  {
    message(std::cout, MessageKind::progress, msg);
  }

  inline void section_title(std::ostream &out, const std::string &label)
  {
    message(out, MessageKind::help, label);
  }

  inline void blank(std::ostream &out = std::cout)
  {
    out << "\n";
  }

  inline void dim_note(std::ostream &out, const std::string &label)
  {
    out << PAD << label << "\n";
  }

  inline std::string link(const std::string &url)
  {
    return color_enabled(std::cout) ? std::string(ACCENT) + url + RESET : url;
  }

} // namespace vix::cli::style

#endif // VIX_CLI_STYLE_HPP
