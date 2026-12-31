#include "../src/distribution/WindowsJunction.hpp"
#include "DistributionTestDirectory.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace d = vix::cli::distribution::detail;
namespace fs = std::filesystem;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
}

int main()
try
{
  for (const auto *path : {u"C:\\Users\\owner\\Vix\\versions\\3.0.2", u"d:\\path with spaces\\\u00e9\\\U0001f30d"})
  {
    const auto encoded = d::junction_data(path);
    require(encoded.valid(), "valid native junction target was rejected");
    const auto decoded = d::junction_target(*encoded.value);
    require(decoded.valid() && *decoded.value == path, "junction target did not round trip exact UTF-16 units");
    for (const auto offset : {0u, 4u, 6u, 8u, 10u, 12u, 14u})
    {
      auto changed = *encoded.value;
      changed[offset] ^= 1u;
      require(!d::junction_target(changed).valid(), "malformed junction tag/length/offset was accepted");
    }
    auto changed = *encoded.value;
    changed.back() = 1;
    require(!d::junction_target(changed).valid(), "unterminated junction target was accepted");
    changed.pop_back();
    require(!d::junction_target(changed).valid(), "truncated junction record was accepted");
    changed = *encoded.value; changed.push_back(0);
    require(!d::junction_target(changed).valid(), "junction trailing bytes were accepted");
    changed = *encoded.value; changed[16] = 'X';
    require(!d::junction_target(changed).valid(), "junction native namespace was not validated");
  }
  for (const auto *path : {u"relative", u"C:relative", u"\\\\server\\share", u"\\??\\C:\\path", u"C:/path"})
    require(!d::junction_data(path).valid(), "unsupported junction locator was accepted");
  auto longPath = u"C:\\" + std::u16string(5000, u'x');
  require(!d::junction_data(longPath).valid(), "junction exceeded the native reparse record bound");
  auto nulPath = std::u16string{u"C:\\file"}; nulPath.push_back(0); nulPath += u"hidden";
  require(!d::junction_data(nulPath).valid(), "junction target contains an embedded NUL");

#ifdef _WIN32
  // This is a real filesystem test when built on Windows, not a simulated
  // claim that Linux encoding fixtures qualify activation on Windows.
  vix::cli::tests::DistributionTestDirectory fixture{"junction"};
  const auto first = fixture.root / fs::path{u8"versions/old \u00e9"};
  const auto second = fixture.root / fs::path{u8"versions/new \u00e9"};
  fs::create_directories(first); fs::create_directories(second);
  std::ofstream(first / "content", std::ios::binary) << "old";
  std::ofstream(second / "content", std::ios::binary) << "new";
  const auto pointer = fixture.root / fs::path{u8"current \u00e9"};
  auto created = d::replace_junction(pointer, first, {});
  if (!created.valid()) throw std::runtime_error(created.error->message);
  const auto old = d::read_junction(pointer);
  require(old.valid() && old.value->has_value() && **old.value == first, "created junction points to another directory");
  require(d::replace_junction(pointer, second, first).valid(), "existing junction could not be replaced in place");
  const auto current = d::read_junction(pointer);
  require(current.valid() && **current.value == second, "replacement did not expose the requested directory");
  std::ifstream input(pointer / "content", std::ios::binary); std::string content;
  input >> content; input.close();
  require(content == "new", "junction lookup still observes the previous directory");
  require(!d::replace_junction(pointer, first, first).valid(), "stale expected junction was overwritten");
  const auto unrelated = fixture.root / "unrelated"; fs::create_directory(unrelated);
  require(!d::replace_junction(unrelated, first, {}).valid() && fs::is_directory(unrelated),
      "junction publication replaced an unrelated directory");
  require(d::remove_junction(pointer, second).valid(), "managed junction could not be retired safely");
  require(!fs::exists(pointer) && fs::is_regular_file(first / "content") && fs::is_regular_file(second / "content"),
      "junction retirement traversed a version directory");
#endif
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
