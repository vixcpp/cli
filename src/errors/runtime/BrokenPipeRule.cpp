/**
 *
 *  @file BrokenPipeRule.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira. All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 *
 */
#include <vix/cli/errors/runtime/IRuntimeErrorRule.hpp>
#include <vix/env/Legacy.hpp>
#include <vix/cli/errors/runtime/RuntimeRuleUtils.hpp>

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace vix::cli::errors::runtime
{
  namespace
  {
    enum class BrokenPipeKind
    {
      BrokenPipe,
      ConnectionReset,
      WriteFailed,
      GenericPeerClosed,
    };

    BrokenPipeKind classify_issue(
        const std::string &log)
    {
      if (icontains(log, "Broken pipe") ||
          icontains(log, "EPIPE"))
      {
        return BrokenPipeKind::BrokenPipe;
      }

      if (icontains(log, "connection reset by peer") ||
          icontains(log, "ECONNRESET"))
      {
        return BrokenPipeKind::ConnectionReset;
      }

      if (icontains(log, "write failed"))
        return BrokenPipeKind::WriteFailed;

      return BrokenPipeKind::GenericPeerClosed;
    }

    std::string choose_message(
        const std::string &log)
    {
      switch (classify_issue(log))
      {
      case BrokenPipeKind::ConnectionReset:
        return "connection was reset";

      case BrokenPipeKind::BrokenPipe:
      case BrokenPipeKind::WriteFailed:
        return "connection closed during write";

      case BrokenPipeKind::GenericPeerClosed:
      default:
        return "connection closed unexpectedly";
      }
    }

    std::string choose_description(
        const std::string &log)
    {
      switch (classify_issue(log))
      {
      case BrokenPipeKind::ConnectionReset:
        return "The remote peer closed the connection before the operation completed.";

      case BrokenPipeKind::BrokenPipe:
        return "The program tried to write after the other side had closed the connection.";

      case BrokenPipeKind::WriteFailed:
        return "Data could not be sent because the connection was no longer available.";

      case BrokenPipeKind::GenericPeerClosed:
      default:
        return "The connection ended before all data could be sent.";
      }
    }

    std::string choose_hint(
        const std::string &log)
    {
      switch (classify_issue(log))
      {
      case BrokenPipeKind::ConnectionReset:
        return "handle peer disconnections and retry only when repeating the operation is safe";

      case BrokenPipeKind::BrokenPipe:
        return "check the write result and stop sending after the connection closes";

      case BrokenPipeKind::WriteFailed:
        return "check the returned error before attempting another write";

      case BrokenPipeKind::GenericPeerClosed:
      default:
        return "handle connection closure before sending more data";
      }
    }

    std::vector<std::string>
    source_patterns_for_broken_pipe()
    {
      return {
          "async_write",
          "asio::write",
          ".write(",
          "::write(",
          "send(",
          "sendto(",
          "sendmsg(",
      };
    }

    bool looks_like_broken_pipe_log(
        const std::string &log)
    {
      if (icontains(log, "Broken pipe") ||
          icontains(log, "EPIPE") ||
          icontains(log, "connection reset by peer") ||
          icontains(log, "ECONNRESET"))
      {
        return true;
      }

      /*
       * "write failed" alone can describe many unrelated
       * operations. Require network or stream context.
       */
      if (icontains(log, "write failed") &&
          (icontains(log, "socket") ||
           icontains(log, "stream") ||
           icontains(log, "connection")))
      {
        return true;
      }

      return false;
    }

  } // namespace

  class BrokenPipeRule final : public IRuntimeErrorRule
  {
  public:
    bool match(
        const std::string &log,
        const std::filesystem::path &sourceFile) const override
    {
      (void)sourceFile;

      return looks_like_broken_pipe_log(log);
    }

    diagnostics::Diagnostic interpret(
        const std::string &log,
        const std::filesystem::path &sourceFile) const override
    {
      const std::string message =
          choose_message(log);

      const std::string description =
          choose_description(log);

      const std::string hint =
          choose_hint(log);

      RuntimeLocation location =
          find_best_runtime_location(
              log,
              sourceFile);

      if (!location.valid())
      {
        /*
         * Preserve the existing location contract.
         *
         * When the runtime provides no location, search for
         * a likely write operation in the supplied source.
         */
        location =
            find_best_runtime_location_or_source_hint(
                log,
                sourceFile,
                source_patterns_for_broken_pipe());
      }

      auto finding = make_runtime_diagnostic("BrokenPipeRule", message, description, location,
          {hint});
      return finding;
    }

  };

  std::unique_ptr<IRuntimeErrorRule>
  makeBrokenPipeRule()
  {
    return std::make_unique<BrokenPipeRule>();
  }
} // namespace vix::cli::errors::runtime
