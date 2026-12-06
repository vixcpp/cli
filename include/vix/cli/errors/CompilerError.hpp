/**
 *
 *  @file CompilerError.hpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 */
#ifndef VIX_COMPILER_ERROR_HPP
#define VIX_COMPILER_ERROR_HPP

#include <string>
#include <vector>

namespace vix::cli::errors
{
  struct CompilerRelatedNote
  {
    std::string file;
    int line = 0;
    int column = 0; // zero if the backend did not report one
    std::string message;
  };

  /// Represents a single compiler error extracted from the build log.
  struct CompilerError
  {
    /// Full path to the source file reported by the compiler.
    std::string file;
    /// 1-based line number in the source file.
    int line = 0;
    /// 1-based column number in the source file.
    int column = 0;
    /// Optional inclusive end column supplied by a compiler underline.
    /// Zero means the compiler reported only a start column.
    int endColumn = 0;
    /// Human-readable error message (without the file:line:column prefix).
    std::string message;
    /// Raw line as seen in the compiler output (for debugging/fallbacks).
    std::string raw;
    std::string severity{"error"};
    std::vector<CompilerRelatedNote> relatedNotes;
  };
} // namespace vix::cli::errors

#endif
