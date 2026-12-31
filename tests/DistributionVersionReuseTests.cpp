#include "../src/distribution/DistributionTreeComparison.hpp"
#include "../src/distribution/OwnedInstallationTree.hpp"
#include "DistributionTestDirectory.hpp"

#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace d = vix::cli::distribution;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
  void write(const fs::path &path, std::string_view bytes)
  {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    output.close();
    require(output.good(), "cannot prepare version-reuse fixture");
  }
}

int main()
try
{
  vix::cli::tests::DistributionTestDirectory fixture{"version-reuse"};
  const auto expected = fixture.root / "expected", actual = fixture.root / "actual";
  write(expected / "bin/vix", std::string_view{"vix\0binary", 10});
  write(expected / fs::path{u8"include/\u00e9 header.hpp"}, "41");
  write(expected / "data/real.txt", "identical");
  write(expected / "data/other.txt", "identical");
  fs::create_directories(expected / "empty-directory");
  fs::copy(expected, actual, fs::copy_options::recursive);
  const auto check = [&](bool equal, const char *message)
  {
    const auto result = d::detail::distribution_trees_match(expected, actual);
    if (!result.valid()) throw std::runtime_error(result.error->message);
    require(*result.value == equal, message);
  };
  check(true, "identical verified release trees did not match");
  const auto header = actual / fs::path{u8"include/\u00e9 header.hpp"};
  const auto time = fs::last_write_time(header);
  write(header, "42"); fs::last_write_time(header, time);
  check(false, "same-size content with restored time was reused");
  write(header, "41"); fs::last_write_time(header, time);
  check(true, "restored exact content did not match");
  write(actual / "extra", "unexpected");
  check(false, "extra installed file was silently ignored"); fs::remove(actual / "extra");
  fs::remove(actual / "empty-directory");
  check(false, "missing empty directory was ignored"); fs::create_directory(actual / "empty-directory");
  fs::remove(header);
  check(false, "missing installed header was ignored"); write(header, "41");
  fs::remove(header); fs::create_directory(header);
  check(false, "file/directory type change was reused"); fs::remove(header); write(header, "41");
#ifndef _WIN32
  const auto mode = fs::status(actual / "bin/vix").permissions();
  fs::permissions(actual / "bin/vix", fs::perms::owner_exec, fs::perm_options::add);
  check(false, "changed executable permissions were reused");
  fs::permissions(actual / "bin/vix", mode, fs::perm_options::replace);
  fs::create_symlink("real.txt", expected / "data/link");
  fs::create_symlink("real.txt", actual / "data/link");
  check(true, "identical symbolic-link spellings were not preserved");
  fs::remove(actual / "data/link"); fs::create_symlink("other.txt", actual / "data/link");
  check(false, "different symbolic link to identical content was reused");
  fs::remove(actual / "data/link"); fs::create_symlink("real.txt", actual / "data/link");
  fs::create_directory_symlink(".", expected / "self");
  fs::create_directory_symlink(".", actual / "self");
  check(true, "directory symbolic links were followed during bounded inventory");
#endif
  fs::create_hard_link(actual / "bin/vix", actual / "hardlink");
  const auto aliased = d::detail::distribution_trees_match(expected, actual);
  require(!aliased.valid() && aliased.error->code == d::ErrorCode::invalid_distribution,
      "unexpected hardlink alias was admitted");
  fs::remove(actual / "hardlink");
  check(true, "original content did not recover after retiring an alias");
  const auto missing = d::detail::distribution_trees_match(expected, fixture.root / "missing");
  require(!missing.valid() && missing.error->code == d::ErrorCode::invalid_distribution,
      "missing release root was considered a valid reusable version");
  const auto owned = fixture.root / "owned-staging";
  const auto outside = fixture.root / "outside-preserved";
  write(owned / "nested/sealed-file", "staging");
  write(outside / "preserved", "outside");
#ifdef _WIN32
  require(SetFileAttributesW((owned / "nested/sealed-file").c_str(), FILE_ATTRIBUTE_READONLY) != 0,
      "cannot seal Windows staging fixture");
  const auto linked = d::detail::replace_junction(owned / "outside-link", outside, {});
  require(linked.valid(), "cannot prepare Windows staging junction fixture");
#else
  fs::permissions(owned / "nested/sealed-file", fs::perms::owner_read, fs::perm_options::replace);
  fs::create_directory_symlink(outside, owned / "outside-link");
#endif
  const auto retired = d::detail::retire_owned_installation_tree(owned);
  require(retired.valid() && !fs::exists(owned) && fs::is_regular_file(outside / "preserved"),
      "owned staging retirement failed or followed a directory alias outside staging");
  require(d::detail::retire_owned_installation_tree(owned).valid(), "missing owned staging could not be retired idempotently");
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
