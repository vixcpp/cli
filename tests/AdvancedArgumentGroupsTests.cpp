#include "../src/commands/AdvancedArgumentGroups.hpp"

#include <cstdlib>
#include <cstdio>
#include <string>
#include <vector>

#define CHECK(expression) do { if (!(expression)) { \
  std::fprintf(stderr, "check failed: %s\n", #expression); std::abort(); \
} } while (false)

int main()
{
  using vix::commands::detail::normalize_advanced_argument_groups;
  const auto grouped = normalize_advanced_argument_groups({
    "main.cpp", "-r", "-c", "-Wall", "-Wextra", "-Wpedantic", "-l", "-pthread", "-lm",
    "-c=-DSPACE=hello world", "--compiler=--quiet", "--linker=--help", "--", "--port", "8080"});
  CHECK(grouped.valid());
  CHECK(grouped.arguments == (std::vector<std::string>{
    "main.cpp", "-r", "--compiler-arg=-Wall", "--compiler-arg=-Wextra",
    "--compiler-arg=-Wpedantic", "--linker-arg=-pthread", "--linker-arg=-lm",
    "--compiler-arg=-DSPACE=hello world", "--compiler-arg=--quiet",
    "--linker-arg=--help", "--", "--port", "8080"}));

  const auto cmake = normalize_advanced_argument_groups({
    "-m", "-DFOO=ON", "-DBAR=OFF", "--quiet", "--cmake=-DSPACE=two words"});
  CHECK(cmake.valid());
  CHECK(cmake.arguments == (std::vector<std::string>{
    "--cmake=-DFOO=ON", "--cmake=-DBAR=OFF", "--quiet", "--cmake=-DSPACE=two words"}));

  const auto repeated = normalize_advanced_argument_groups({
    "-c", "-Wall", "-c", "-Wextra", "-l", "-lm", "-r", "-l=-pthread"});
  CHECK(repeated.valid());
  CHECK(repeated.arguments == (std::vector<std::string>{
    "--compiler-arg=-Wall", "--compiler-arg=-Wextra", "--linker-arg=-lm",
    "-r", "--linker-arg=-pthread"}));

  const auto legacy = normalize_advanced_argument_groups({
    "--compiler-arg", "--help", "--linker-arg=-lm"});
  CHECK(legacy.valid());
  CHECK(legacy.arguments == (std::vector<std::string>{
    "--compiler-arg", "--help", "--linker-arg=-lm"}));
  CHECK(!normalize_advanced_argument_groups({"-c", "--"}).valid());
  CHECK(!normalize_advanced_argument_groups({"-m", "--quiet"}).valid());
  const auto emission = normalize_advanced_argument_groups({"app", "-c", "-O2", "--emit=object", "-l", "-pthread", "-e", "artifact"});
  CHECK(emission.valid());
  CHECK(emission.arguments == (std::vector<std::string>{"app", "--compiler-arg=-O2", "--emit=object", "--linker-arg=-pthread", "-e", "artifact"}));
  CHECK(vix::commands::detail::has_native_emission_request({"main.cpp", "--emit=assembly"}));
  CHECK(!vix::commands::detail::has_native_emission_request({"main.cpp", "--", "-e", "all"}));
  CHECK(!vix::commands::detail::has_native_emission_request({"main.cpp", "--compiler-arg", "-e"}));
  const auto authority = normalize_advanced_argument_groups({"app", "-c", "-O2", "--backend", "native", "-l", "-pthread", "--backend= native"});
  CHECK(authority.valid());
  CHECK(authority.arguments == (std::vector<std::string>{"app", "--compiler-arg=-O2", "--backend", "native", "--linker-arg=-pthread", "--backend= native"}));
  return 0;
}
