/**
 *
 *  @file RuntimeRuleUtils.hpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 */
#ifndef VIX_RUNTIME_RULE_UTILS_HPP
#define VIX_RUNTIME_RULE_UTILS_HPP

#include <vix/cli/diagnostics/Diagnostic.hpp>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace vix::cli::errors::runtime
{
  struct RuntimeLocation
  {
    std::filesystem::path file{};
    int line = 0;
    int column = 0;
    bool inferred = false;

    [[nodiscard]] bool valid() const noexcept
    {
      return !file.empty() && line > 0;
    }
  };

  bool icontains(const std::string &text, const std::string &needle);

  bool runtime_technical_details_enabled();

  std::string strip_line_comment(const std::string &line);

  std::optional<std::vector<std::string>> read_file_lines(
      const std::filesystem::path &path);

  RuntimeLocation find_best_runtime_location(
      const std::string &log,
      const std::filesystem::path &sourceFile);

  RuntimeLocation find_best_runtime_location_or_source_hint(
      const std::string &log,
      const std::filesystem::path &sourceFile,
      const std::vector<std::string> &sourcePatterns);

  diagnostics::Diagnostic make_runtime_diagnostic(
      std::string rule, std::string title, std::string description,
      const RuntimeLocation &location, std::vector<std::string> hints);
} // namespace vix::cli::errors::runtime

#endif
