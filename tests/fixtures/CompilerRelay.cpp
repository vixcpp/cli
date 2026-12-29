#include <vix/engine/Process.hpp>
#include <vix/env/Get.hpp>
#include <algorithm>
#include <chrono>
#include <thread>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace fs = std::filesystem;
namespace
{
  char marker(const fs::path &path)
  { std::ifstream input(path, std::ios::binary); input.seekg(-1, std::ios::end); char value{}; input.get(value); return value; }
  void replace_if_requested(const fs::path &self, std::string_view variable)
  {
    const auto request = vix::env::get(variable);
    if (!request || !fs::is_regular_file(request.value())) return;
    std::ifstream input(request.value()); char value{}; input.get(value); input.close();
    if (value != 'A' && value != 'B') throw std::runtime_error("invalid compiler replacement marker");
    const auto pending = self.parent_path() / "owned compiler replacement";
    fs::copy_file(self, pending);
    { std::fstream output(pending, std::ios::binary | std::ios::in | std::ios::out); output.seekp(-1, std::ios::end); output.put(value); }
    fs::last_write_time(pending, fs::last_write_time(self));
    fs::rename(pending, self); fs::remove(request.value());
  }
}
int main(int argc, char **argv)
{
  if (argc < 2) return 2;
  const auto self = fs::absolute(argv[0]);
  const auto body = marker(self);
  vix::engine::process::Command command;
  command.argv = {VIX_TEST_RELAY_COMPILER, body == 'B' ? "-DVIX_RELAY_VALUE=42" : "-DVIX_RELAY_VALUE=41"};
  for (int index = 1; index < argc; ++index) command.argv.emplace_back(argv[index]);
  const bool compile = (std::find(command.argv.begin(), command.argv.end(), "-MMD") != command.argv.end() ||
      std::find(command.argv.begin(), command.argv.end(), "-MD") != command.argv.end()) &&
      std::find(command.argv.begin(), command.argv.end(), "-###") == command.argv.end();
  if (compile)
    if (const auto log = vix::env::get("VIX_TEST_RELAY_LOG"))
    { std::ofstream output(log.value(), std::ios::app); output << body << '\n'; }
  if (std::find(command.argv.begin(), command.argv.end(), "-###") != command.argv.end())
    if (const auto delay = vix::env::get("VIX_TEST_RELAY_DELAY_QUERY"); delay && fs::is_regular_file(delay.value()))
    {
      { std::ofstream ready(delay.value() + ".started"); ready << "ready"; }
      while (fs::exists(delay.value())) std::this_thread::sleep_for(std::chrono::milliseconds{10});
      { std::ofstream resumed(delay.value() + ".resumed"); resumed << "resumed"; }
    }
  const auto result = vix::engine::process::execute(command);
  std::cout << result.output;
  if (compile) replace_if_requested(self, "VIX_TEST_RELAY_REPLACE_AFTER_COMPILE");
  else if (std::find(command.argv.begin(), command.argv.end(), "-###") != command.argv.end() ||
      std::find(command.argv.begin(), command.argv.end(), "-dumpmachine") != command.argv.end())
    replace_if_requested(self, "VIX_TEST_RELAY_REPLACE_AFTER_QUERY");
  return result.started ? result.exitCode : 127;
}
