// A standalone standard-library consumer: no installed Vix SDK is involved.
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>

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
  if (argc != 6 || std::string{argv[1]} != "with space" || !std::string{argv[2]}.empty() ||
      std::string{argv[3]} != "$<CONFIG>;literal" || std::string{argv[4]} != "\nleading" ||
      std::string{argv[5]} != "quote\"backslash\\]]") return 11;
  const auto value = environment("VIX_TEST_VALUE");
  const auto empty = environment("VIX_TEST_EMPTY");
  const auto marker = environment("VIX_TEST_MARKER");
  if (!value || *value != "\n; $<CONFIG> [[ ]] \" \\" || !empty || !empty->empty() || !marker) return 12;
  std::ofstream output(*marker, std::ios::binary);
  output << "observed all test arguments and environment\n";
  output.close();
  return output.good() ? 0 : 13;
}
