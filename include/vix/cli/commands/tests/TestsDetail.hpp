/**
 *
 *  @file TestsDetail.hpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 */
#ifndef VIX_TESTS_DETAIL_HPP
#define VIX_TESTS_DETAIL_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <vix/cli/commands/DiagnosticMode.hpp>
#include <vix/cli/project/ProjectLocation.hpp>

namespace vix::commands::TestsCommand::detail
{
  namespace fs = std::filesystem;
  using DiagnosticMode = ::vix::cli::commands::DiagnosticMode;

  struct Options
  {
    bool watch = false;
    bool list = false;
    bool failFast = false;
    bool ctestMode = false;
    bool verbose = false;
    bool quiet = false;
    DiagnosticMode diagnosticMode{DiagnosticMode::None};
    ::vix::cli::commands::DiagnosticRequest diagnosticRequest{};
    bool parseFailed = false;
    std::string parseError;
    // Literal, case-sensitive substring filter over registered test names.
    std::optional<std::string> exactTestName;
    std::string testPattern;
    std::string preset{"dev-ninja"};

    fs::path projectDir;
    std::vector<std::string> ctestArgs;
    std::optional<vix::cli::project::ProjectSystem> projectSystem;
    // Explicit target selection is distinct from absent selection, including
    // the spelling "native". Relative SDK paths belong to the invocation cwd.
    std::optional<std::string> targetTriple;
    fs::path sysroot;
  };

  Options parse(const std::vector<std::string> &args);
}

#endif
