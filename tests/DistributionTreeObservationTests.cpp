#include "../src/distribution/DistributionTreeComparison.hpp"
#include "DistributionTestDirectory.hpp"
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
namespace d = vix::cli::distribution::detail;
void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
int main() try
{
  vix::cli::tests::DistributionTestDirectory fixture{"tree-observation"};
  const auto root = fixture.root / "payload"; fs::create_directories(root / "include"); fs::create_directory(root / "empty");
  const auto file = root / "include/value.hpp";
  const auto write = [](const fs::path &path, std::string_view text) {
    std::ofstream output(path, std::ios::binary); output << text; output.close();
    require(output.good(), "cannot write owned tree fixture");
  };
  write(file, "value=41");
  const auto time = fs::last_write_time(file);
  const auto first = d::observe_distribution_tree(root);
  require(first.valid() && first.value->entries.size() == 3 && first.value->entries.at("empty") == "directory" &&
      first.value->entries.at("include/value.hpp").starts_with("file:8:"), "bounded tree observation lost files or empty directories");
  vix::engine::InputFingerprintSession observations;
  require(d::distribution_tree_observations_match(*first.value, observations), "fresh tree witness is already stale");
  write(file, "value=42"); fs::last_write_time(file, time);
  const auto changed = d::observe_distribution_tree(root);
  require(changed.valid() && changed.value->entries != first.value->entries &&
      !d::distribution_tree_observations_match(*first.value, observations), "same-size restored-time content change reused stale ownership evidence");
  write(file, "value=41"); fs::last_write_time(file, time);
  const auto restored = d::observe_distribution_tree(root);
  require(restored.valid() && restored.value->entries == first.value->entries,
      "return to identical content changed its ownership identity");
  const auto clone = fixture.root / "clone"; fs::copy(root, clone, fs::copy_options::recursive);
  const auto equal = d::distribution_trees_match(root, clone);
  require(equal.valid() && *equal.value, "recovery comparison changed after shared observation extraction");
  write(clone / "user-content", "preserve");
  const auto extra = d::distribution_trees_match(root, clone);
  require(extra.valid() && !*extra.value, "additional unowned file was silently accepted");
  fs::create_hard_link(file, fixture.root / "hardlink");
  const auto linked = d::observe_distribution_tree(root);
  require(!linked.valid() && linked.error->message.find("hardlink") != std::string::npos,
      "unsafe file aliases were accepted or rejected for an unrelated reason");
  fs::remove(fixture.root / "hardlink");
#ifndef _WIN32
  write(fixture.root / "outside", "outside ownership");
  fs::create_symlink("../outside", root / "reference");
  const auto symbolic = d::observe_distribution_tree(root);
  require(symbolic.valid() && symbolic.value->entries.at("reference") == "link:../outside",
      "symbolic reference was followed instead of inventoried literally");
  write(fixture.root / "outside", "external user change");
  require(d::distribution_tree_observations_match(*symbolic.value, observations), "observation authorized unrelated referenced data");
  fs::create_directory_symlink(root, fixture.root / "aliased");
  const auto aliased = d::observe_distribution_tree(fixture.root / "aliased");
  require(!aliased.valid() && aliased.error->message.find("aliased directory") != std::string::npos,
      "aliased inventory root was traversed");
#endif
  std::size_t exhausted = 64u * 1024u * 1024u + 1;
  const auto overBudget = d::observe_distribution_tree_entries(root, observations, exhausted);
  require(!overBudget.valid() && overBudget.error->message.find("budget") != std::string::npos,
      "exhausted witness budget wrapped around or was ignored");
  std::cout << "Distribution tree content, namespace freshness, A-B-A, aliases, ownership and bounded recovery comparison PASS\n";
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
