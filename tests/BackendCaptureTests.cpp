#include <vix/cli/cmake/CMakeBuild.hpp>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <chrono>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#include <fcntl.h>
#endif
static void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
int main(int argc, char **argv)
{
  if (argc > 1)
  {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    std::array<char, 65536> bytes{};
    for (int i = 0; i < 32; ++i)
    {
      if (std::fwrite(bytes.data(), 1, bytes.size(), stdout) != bytes.size()) return 9;
      if (std::fwrite(bytes.data(), 1, bytes.size(), stderr) != bytes.size()) return 10;
    }
    return 0;
  }
  namespace b = vix::cli::build;
  namespace fs = std::filesystem;
  try
  {
    const std::vector<std::string> command{fs::absolute(argv[0]).string(), "child"};
    std::string evidence;
    std::ostringstream diagnostic;
    auto *saved = std::cerr.rdbuf(diagnostic.rdbuf());
    const auto captured = b::run_process_capture(command, {}, evidence);
    std::cerr.rdbuf(saved);
    require(captured.exitCode == 0 && !captured.captureComplete, "preserve exit and explicit incomplete capture");
    require(evidence.size() == 1024 * 1024, "bounded retained backend evidence");
    require(diagnostic.str().find("capture is incomplete") != std::string::npos, "capture limit visibility");
    const auto log = fs::temp_directory_path() / ("vix-capture-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".log");
    std::size_t forwarded = 0;
    const auto live = b::run_process_live_to_log(command, {}, log, true, false, false,
      [&](std::string_view bytes) { forwarded += bytes.size(); }, false);
    const auto size = fs::file_size(log);
    fs::remove(log);
    require(live.exitCode == 0 && live.captureComplete, "live backend capture status");
    require(forwarded == 4 * 1024 * 1024 && size == forwarded, "bounded retention must not truncate forwarding/log bytes");
    require(live.capturedFirstLine.size() <= 4096, "bounded first-line summary");
#ifndef _WIN32
    const auto display = log.string() + ".display";
    const int savedOutput = ::dup(STDOUT_FILENO);
    const int displayFd = ::open(display.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    require(savedOutput >= 0 && displayFd >= 0, "display fixture descriptors");
    require(::dup2(displayFd, STDOUT_FILENO) >= 0, "redirect display fixture");
    ::close(displayFd);
    const auto displayed = b::run_process_live_to_log(command, {}, log, false, false, false, {}, false);
    require(::dup2(savedOutput, STDOUT_FILENO) >= 0, "restore display fixture");
    ::close(savedOutput);
    const auto displaySize = fs::file_size(display);
    fs::remove(display);
    fs::remove(log);
    require(displayed.exitCode == 0 && displaySize == 4 * 1024 * 1024,
            "newline-free display is streamed without truncation or synthetic newlines");
#endif
  }
  catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
