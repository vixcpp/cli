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

static int cli_main(int argc, char **argv)
{
  try
  {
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
