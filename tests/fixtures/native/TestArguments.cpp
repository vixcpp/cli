// A standalone standard-library consumer: no installed Vix SDK is involved.
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <chrono>
#include <thread>
#include <iostream>
#ifndef _WIN32
#include <csignal>
#endif

std::optional<std::string> environment(const char *name)
{
#ifdef _WIN32
  char *value = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&value, &size, name) != 0 || !value) return std::nullopt;
  std::string result{value};
  std::free(value);
  return result;
#else
  const char *value = std::getenv(name);
  return value ? std::optional<std::string>{value} : std::nullopt;
#endif
}
int main(int argc, char **argv)
{
  if (argc != 8 || std::string{argv[1]} != "with space" || !std::string{argv[2]}.empty() ||
      std::string{argv[3]} != "$<CONFIG>;literal" || std::string{argv[4]} != "\nleading" ||
      std::string{argv[5]} != "quote\"backslash\\]]" || std::string{argv[6]} != "${VIX_TEST_PROGRAM}" ||
      std::string{argv[7]} != "\\${VIX_TEST_PROGRAM}") return 11;
  const auto value = environment("VIX_TEST_VALUE");
  const auto empty = environment("VIX_TEST_EMPTY");
  const auto marker = environment("VIX_TEST_MARKER");
  if (!value || *value != "\n; $<CONFIG> [[ ]] \" \\ ${VIX_TEST_PROGRAM}" || !empty || !empty->empty() || !marker) return 12;
  const auto mode = environment("VIX_TEST_MODE");
  if (mode && (*mode == "wait" || *mode == "wait-success"))
  {
#ifndef _WIN32
    if (*mode == "wait-success" && std::signal(SIGTERM, [](int) { std::_Exit(0); }) == SIG_ERR) return 14;
#endif
    std::cout << "validated inputs before waiting\n" << std::flush;
    std::this_thread::sleep_for(std::chrono::seconds{30});
  }
  if (mode && *mode == "signal")
  {
#ifndef _WIN32
    std::cout << "validated inputs before signaling\n" << std::flush;
    std::raise(SIGTERM);
#endif
    return 99;
  }
  std::ofstream output(*marker, std::ios::binary);
  output << "observed all test arguments and environment\n";
  output.close();
  if (!output.good()) return 13;
  const auto expected = environment("VIX_TEST_EXIT");
  return expected ? std::stoi(*expected) : 0;
}
