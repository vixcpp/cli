#ifndef VIX_CLI_DISTRIBUTION_DISTRIBUTION_TREE_PUBLICATION_HPP
#define VIX_CLI_DISTRIBUTION_DISTRIBUTION_TREE_PUBLICATION_HPP

#include <vix/cli/distribution/Distribution.hpp>
#include "DistributionTreeComparison.hpp"
#include "OwnedInstallationTree.hpp"

namespace vix::cli::distribution::detail
{
  namespace fs = std::filesystem;
  namespace transaction_detail
  {
    inline Error fail(ErrorCode code, std::string message)
    { return {code, std::move(message)}; }
  }
  inline bool ordinary_directory(const fs::path &path)
  {
    std::error_code error;
    const auto status = fs::symlink_status(path, error);
    if (error || !fs::is_directory(status) || fs::is_symlink(status)) return false;
#ifdef _WIN32
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return false;
#endif
    return true;
  }

  inline Result<bool> promote_release_tree(const fs::path &verifiedRoot, const fs::path &destination,
      std::string_view proof = "authenticated release")
  {
    std::error_code error;
    const auto status = fs::symlink_status(destination, error);
    if (error && error != std::errc::no_such_file_or_directory)
      return {{}, transaction_detail::fail(ErrorCode::staging_failed, "release version destination could not be inspected")};
    if (fs::exists(status))
    {
      if (!ordinary_directory(destination))
        return {{}, transaction_detail::fail(ErrorCode::invalid_distribution, "release version destination is aliased or has a conflicting type")};
      const auto same = distribution_trees_match(verifiedRoot, destination);
      if (!same.valid()) return {{}, same.error};
      if (!*same.value)
        return {{}, transaction_detail::fail(ErrorCode::already_installed, "existing version content differs from the " +
            std::string{proof} + "; refusing to overwrite it")};
      return {false, {}}; // Verified reuse grants no deletion ownership.
    }
    error.clear();
    fs::rename(verifiedRoot, destination, error);
    if (error)
      return {{}, transaction_detail::fail(ErrorCode::staging_failed, "validated release version could not be promoted")};
    return {true, {}};
  }

  struct OwnedDistributionStage
  {
    fs::path path;
    bool active{true};
    explicit OwnedDistributionStage(fs::path value, bool owned = true) : path(std::move(value)), active(owned) {}
    OwnedDistributionStage(const OwnedDistributionStage &) = delete;
    OwnedDistributionStage &operator=(const OwnedDistributionStage &) = delete;
    ~OwnedDistributionStage()
    {
      if (active)
      {
        (void)retire_owned_installation_tree(path);
      }
    }
    void release() { active = false; }
  };

}
#endif
