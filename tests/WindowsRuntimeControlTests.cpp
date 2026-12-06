#include <vix/cli/commands/run/RunDetail.hpp>
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
using namespace vix::commands::RunCommand::detail;
static void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
int main(int argc, char **argv)
{
  if (argc > 1)
  {
    std::fputs("READY\n", stdout); std::fflush(stdout);
    Sleep(INFINITE);
    return 9;
  }
  try
  {
    RuntimeLaunch launch;
    launch.arguments = {std::filesystem::absolute(argv[0]).string(), "child"};
    std::ostringstream diagnostics;
    auto *saved = std::cerr.rdbuf(diagnostics.rdbuf());
    const auto timeout = run_cmd_live_filtered_capture("", "", true, 1, false, true, {}, {}, &launch);
    std::cerr.rdbuf(saved);
    require(timeout.rawStatus == 130 && timeout.exitCode == 124 && timeout.failureHandled,
            "timeout must preserve native termination separately from timeout status");
    require(diagnostics.str().find("error[R0000]: program execution timed out") != std::string::npos,
            "timeout semantic diagnosis");
    require(timeout.stdoutText.find("READY") != std::string::npos && timeout.directChildPid != 0,
            "timeout child progress and ownership");
    std::atomic<bool> ready{false};
    std::string progress;
    const auto cancelled = run_cmd_live_filtered_capture("", "", true, 0, false, true,
      [&](std::string_view bytes) { progress.append(bytes); if (progress.find("READY") != std::string::npos) ready.store(true); },
      [&] { return ready.load(); }, &launch);
    require(cancelled.cancelledByWatch && cancelled.rawStatus == 130 && cancelled.exitCode == 130,
            "ready-gated cancellation and native status");
    require(!cancelled.failureHandled && !cancelled.evidenceComplete &&
            cancelled.stdoutText.find("READY") != std::string::npos,
            "cancellation preserves incomplete evidence without an operational diagnosis");
  }
  catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
