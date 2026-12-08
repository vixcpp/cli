#include <vix/cli/util/ProjectMutation.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
int main(int argc, char **argv)
{
  if (argc != 2)
    return 2;
  const std::filesystem::path root{argv[1]};
  vix::cli::util::ProjectMutationLock lock(root);
  if (!lock.acquired())
    return 3;
  std::string error;
  vix::cli::util::ProjectMutationTransaction transaction(root);
  if (!transaction.stage_write(root / "records/atlas.toml", "interrupted activation", error) ||
      !transaction.stage_write(root / "fixture-never-published", "marker", error))
    return 4;
  transaction.abandon_publish_at_for_test(1);
  if (transaction.commit(error))
    return 5;
  return 0;
}
