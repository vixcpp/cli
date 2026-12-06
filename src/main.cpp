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
#include <iostream>

int main(int argc, char **argv)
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
