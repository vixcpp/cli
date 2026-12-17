/**
 *
 *  @file main.cpp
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
#include <vix/cli/CLI.hpp>
#include <vix/cli/Style.hpp>
#include <exception>
#include <stdexcept>
#include <iostream>

#if defined(__linux__)
#include <array>
#include <cstdlib>
#include <filesystem>
#include <unistd.h>

// The OpenSSL bundled in a complete Linux distribution was built in a
// temporary prefix. Its compiled CA paths do not exist after extraction.
// Set one process-wide default before Requests creates any TLS contexts.
// Explicit OpenSSL overrides always remain authoritative.
static void configure_linux_system_ca()
{
  if (std::getenv("SSL_CERT_FILE") || std::getenv("SSL_CERT_DIR")) return;

  constexpr std::array candidates{
    "/etc/ssl/certs/ca-certificates.crt", // Debian, Ubuntu, Alpine
    "/etc/pki/tls/certs/ca-bundle.crt", // Fedora, RHEL
    "/etc/ssl/ca-bundle.pem", // openSUSE
    "/etc/ssl/cert.pem" // Other Linux distributions
  };
  std::error_code error;
  for (const char *candidate : candidates)
  {
    error.clear();
    if (!std::filesystem::is_regular_file(candidate, error) || error) continue;
    error.clear();
    if (std::filesystem::file_size(candidate, error) == 0 || error) continue;
    if (access(candidate, R_OK) != 0) continue;
    if (setenv("SSL_CERT_FILE", candidate, 0) != 0)
      throw std::runtime_error("Could not configure the Linux system CA store");
    return;
  }
  // Requests still verifies the peer and hostname. Without a usable CA store,
  // its TLS handshake fails closed rather than accepting an untrusted peer.
}
#endif

static int cli_main(int argc, char **argv)
{
  try
  {
#if defined(__linux__)
    configure_linux_system_ca();
#endif
    vix::CLI cli;
    return cli.run(argc, argv);
  }
  catch (const std::exception &ex)
  {
    vix::cli::style::error(std::string("Uncaught exception: ") + ex.what());
    return 1;
  }
  catch (...)
  {
    vix::cli::style::error("Unknown error occurred.");
    return 1;
  }
}

#if defined(_WIN32) && defined(_MSC_VER)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vector>
int wmain(int argc, wchar_t **argv)
{
  try
  {
    std::vector<std::string> arguments;
    arguments.reserve(static_cast<std::size_t>(argc));
    for (int i = 0; i < argc; ++i)
    {
      const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, nullptr, 0,
                                           nullptr, nullptr);
      if (size <= 0)
        throw std::runtime_error("Invalid Unicode command argument");
      std::string value(static_cast<std::size_t>(size), '\0');
      if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[i], -1, value.data(), size,
                               nullptr, nullptr))
        throw std::runtime_error("Could not decode command argument");
      value.pop_back();
      arguments.push_back(std::move(value));
    }
    std::vector<char *> pointers;
    for (auto &argument : arguments)
      pointers.push_back(argument.data());
    pointers.push_back(nullptr);
    return cli_main(argc, pointers.data());
  }
  catch (const std::exception &error)
  {
    vix::cli::style::error(error.what());
    return 2;
  }
}
#else
int main(int argc, char **argv)
{
  return cli_main(argc, argv);
}
#endif
