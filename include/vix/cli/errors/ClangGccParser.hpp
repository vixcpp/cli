/**
 *
 *  @file ClangGccParser.hpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 */
#ifndef VIX_CLANG_GCC_PARSER_HPP
#define VIX_CLANG_GCC_PARSER_HPP

#include <string>
#include <vector>
#include <cstddef>

#include "vix/cli/errors/CompilerError.hpp"

namespace vix::cli::errors
{
  struct BoundedParseLimits
  {
    std::size_t inputBytes{1024 * 1024};
    std::size_t lineBytes{8192};
    std::size_t findings{64};
    std::size_t messageBytes{4096};
    std::size_t rawBytes{8192};
    std::size_t includeFrames{16};
    bool includeWarnings{false};
    bool includeRelatedNotes{false};
    std::size_t relatedNotes{16};
  };

  struct BoundedParseResult
  {
    std::vector<CompilerError> errors;
    bool complete{true};
  };

  class ClangGccParser
  {
  public:
    /// Parse supported GCC, Clang, and MSVC errors from the build log.
    /// Only "error" and "fatal error" entries are returned (warnings ignored).
    static std::vector<CompilerError> parse(const std::string &buildLog);

    /// Bounded opt-in parsing for future diagnostic routes. Incomplete means
    /// input, a line, a finding, or context exceeded a limit; omitted-error
    /// counts are deliberately not guessed.
    static BoundedParseResult parse_bounded(
      const std::string &buildLog, BoundedParseLimits limits = {});
  };
} // namespace vix::cli::errors

#endif
