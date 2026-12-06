/**
 *
 *  @file AddressAlreadyInUseRule.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira. All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the LICENSE file.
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
#include <optional>
#include <regex>
#include <string>
#include <vector>

namespace vix::cli::errors::runtime
{
  namespace
  {

    std::optional<int> try_extract_port(
        const std::string &log)
    {
      /*
       * Prefer an explicit "port <number>" marker.
       *
       * Do not accept a bare ':' before the number here.
       * A pattern such as ':8081' also matches timestamps:
       *
       *   13:10:49
       *      ^^^
       *
       * and would incorrectly report port 10.
       */
      static const std::regex re(
          R"(\bport[ \t]*[:=]?[ \t]*([0-9]{1,5})\b)",
          std::regex::icase);

      std::smatch match;

      if (!std::regex_search(log, match, re))
        return std::nullopt;

      if (match.size() < 2)
        return std::nullopt;

      try
      {
        const int port =
            std::stoi(match[1].str());

        if (port > 0 && port <= 65535)
          return port;
      }
      catch (...)
      {
        return std::nullopt;
      }

      return std::nullopt;
    }

    std::string choose_message(
        const std::string &log)
    {
      if (try_extract_port(log))
        return "port is already in use";

      return "address is already in use";
    }

    std::string choose_description(
        const std::string &log)
    {
      if (const auto port = try_extract_port(log))
      {
        return "Port " +
               std::to_string(*port) +
               " is already being used by another process.";
      }

      return "This network address is already being used by another process.";
    }

    std::string choose_hint(
        const std::string &log)
    {
      if (const auto port = try_extract_port(log))
      {
        return "stop the process using port " +
               std::to_string(*port) +
               " or choose another port";
      }

      return "stop the process using this address or choose another host or port";
    }

    std::vector<std::string>
    source_patterns_for_addr_in_use()
    {
      return {
          "bind(",
          "listen(",
          "SERVER_PORT",
          "socket",
          "port",
          "host",
      };
    }

    bool looks_like_addr_in_use_log(
        const std::string &log)
    {
      if (icontains(log, "Address already in use") ||
          icontains(log, "address already in use") ||
          icontains(log, "EADDRINUSE"))
      {
        return true;
      }

      if (icontains(log, "port already in use"))
        return true;

      return false;
    }

  } // namespace

  class AddressAlreadyInUseRule final
      : public IRuntimeErrorRule
  {
  public:
    bool match(
        const std::string &log,
        const std::filesystem::path &sourceFile) const override
    {
      (void)sourceFile;

      return looks_like_addr_in_use_log(log);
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
         * Preserve the existing runtime-location contract.
         *
         * When the runtime log has no location, search the
         * source for the most relevant network operation.
         */
        location =
            find_best_runtime_location_or_source_hint(
                log,
                sourceFile,
                source_patterns_for_addr_in_use());
      }

      auto finding = make_runtime_diagnostic("AddressAlreadyInUseRule", message, description, location,
          {hint});
#if defined(__linux__)
      if (const auto port = try_extract_port(log))
        finding.helps.push_back("inspect: lsof -i :" + std::to_string(*port) + " or ss -lptn");
#endif
      return finding;
    }

  };

  std::unique_ptr<IRuntimeErrorRule>
  makeAddressAlreadyInUseRule()
  {
    return std::make_unique<
        AddressAlreadyInUseRule>();
  }
} // namespace vix::cli::errors::runtime
