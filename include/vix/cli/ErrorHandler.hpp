/**
 *
 *  @file ErrorHandler.hpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 */
#ifndef VIX_ERROR_HANDLER_HPP
#define VIX_ERROR_HANDLER_HPP

#include <filesystem>
#include <string>

namespace vix::cli
{
  namespace fs = std::filesystem;

  class ErrorHandler
  {
  public:
    // Returns true only when a bounded compiler/linker finding was presented.
    // Other build and operational failures retain their existing owner.
    static bool printCompilerOrLinkerErrors(const std::string &buildLog,
                                            bool verbose = false,
                                            const fs::path &projectRoot = {});
    static bool printCompilerWarnings(const std::string &buildLog,
                                      bool verbose = false);
    static bool printBuildErrors(
        const std::string &buildLog,
        const fs::path &sourceFile,
        const std::string &contextMessage,
        bool verbose);

    // Compatibility overload for callers that do not expose a verbose mode.
    static bool printBuildErrors(
        const std::string &buildLog,
        const fs::path &sourceFile,
        const std::string &contextMessage = "Script build failed");
  };
} // namespace vix::cli

#endif
