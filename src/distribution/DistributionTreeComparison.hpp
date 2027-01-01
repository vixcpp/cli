#ifndef VIX_CLI_DISTRIBUTION_TREE_COMPARISON_HPP
#define VIX_CLI_DISTRIBUTION_TREE_COMPARISON_HPP

#include <vix/cli/distribution/Distribution.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/engine/ObjectCache.hpp>

#include <map>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace vix::cli::distribution::detail
{
  using DistributionTreeEntries = std::map<std::string, std::string>;
  using DistributionTreeWitnesses = std::vector<std::pair<std::filesystem::path, std::string>>;
  struct DistributionTreeObservation
  {
    std::filesystem::path root;
    DistributionTreeEntries entries;
    DistributionTreeWitnesses witnesses;
  };
  // Common bounded observation for recovery comparisons and installation
  // ownership. Content identities are not a cache or a success certificate.
  inline Result<DistributionTreeObservation> observe_distribution_tree_entries(const std::filesystem::path &root,
      vix::engine::InputFingerprintSession &fingerprints, std::size_t &observationBytes)
  {
    namespace fs = std::filesystem;
    if (observationBytes > 64u * 1024u * 1024u)
      return {{}, Error{ErrorCode::invalid_distribution, "release observation exceeds its witness budget"}};
    DistributionTreeWitnesses witnesses;
    const auto observe = [&](DistributionTreeWitnesses &output, const fs::path &base, const fs::path &path) {
      const auto identity = fingerprints.file_observation_identity(path, false);
      if (!identity || identity->size() > 64u * 1024u * 1024u - observationBytes) return false;
      observationBytes += identity->size();
      output.emplace_back(path == base ? fs::path{} : path.lexically_relative(base), *identity);
      return true;
    };
    DistributionTreeEntries entries;
    std::vector<fs::path> pending{root};
    std::uint64_t payloadBytes = 0;
    std::size_t nameBytes = 0, nodes = 0;
    while (!pending.empty())
    {
      auto directory = std::move(pending.back()); pending.pop_back();
      std::error_code error;
      const auto directoryStatus = fs::symlink_status(directory, error);
      if (error || !fs::is_directory(directoryStatus) || fs::is_symlink(directoryStatus))
        return {{}, Error{ErrorCode::invalid_distribution, "release inventory contains an unavailable or aliased directory"}};
#ifdef _WIN32
      const auto attributes = GetFileAttributesW(directory.c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return {{}, Error{ErrorCode::invalid_distribution, "release inventory contains an unexpected Windows directory reparse point"}};
#endif
      if (!observe(witnesses, root, directory))
        return {{}, Error{ErrorCode::invalid_distribution, "release directory identity could not be observed within its budget"}};
      fs::directory_iterator iterator{directory, error}, end;
      if (error) return {{}, Error{ErrorCode::invalid_distribution, "release directory could not be inventoried"}};
      while (iterator != end)
      {
        const auto path = iterator->path();
        iterator.increment(error);
        if (error) return {{}, Error{ErrorCode::invalid_distribution, "release directory changed during inventory"}};
        const auto relative = path.lexically_relative(root);
        const auto name = util::native_path_text(relative);
        if (++nodes > 100000 || name.empty() || name.size() > 4096 || name.size() > 16u * 1024u * 1024u - nameBytes)
          return {{}, Error{ErrorCode::invalid_distribution, "release inventory exceeds its entry or name budget"}};
        nameBytes += name.size();
        if (!observe(witnesses, root, path))
          return {{}, Error{ErrorCode::invalid_distribution, "release entry identity could not be observed within its budget"}};
        const auto status = fs::symlink_status(path, error);
        if (error) return {{}, Error{ErrorCode::invalid_distribution, "release entry type is unavailable"}};
        std::string identity;
        if (fs::is_symlink(status))
        {
          const auto target = fs::read_symlink(path, error);
          const auto targetBytes = target.u8string();
          const std::string text{targetBytes.begin(), targetBytes.end()};
          if (error || text.size() > 4096 || text.size() > 16u * 1024u * 1024u - nameBytes)
            return {{}, Error{ErrorCode::invalid_distribution, "release symbolic link could not be observed within its bound"}};
          nameBytes += text.size();
          identity = "link:" + text;
        }
        else
        {
#ifdef _WIN32
          const auto entryAttributes = GetFileAttributesW(path.c_str());
          if (entryAttributes == INVALID_FILE_ATTRIBUTES || (entryAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
            return {{}, Error{ErrorCode::invalid_distribution, "release entry contains an unexpected Windows reparse point"}};
#endif
          if (fs::is_directory(status))
          { identity = "directory"; pending.push_back(path); }
          else if (fs::is_regular_file(status))
          {
            const auto size = fs::file_size(path, error);
            if (error || size > 256ull * 1024ull * 1024ull || size > 512ull * 1024ull * 1024ull - payloadBytes)
              return {{}, Error{ErrorCode::invalid_distribution, "release file exceeds its individual or aggregate payload budget"}};
            payloadBytes += size;
            if (fs::hard_link_count(path, error) != 1 || error)
              return {{}, Error{ErrorCode::invalid_distribution, "release file has unsafe hardlink aliases"}};
            const auto hash = fingerprints.sha256_file_identity_bounded(path, size);
            if (!hash) return {{}, Error{ErrorCode::invalid_distribution, "release file could not be fingerprinted consistently"}};
            identity = "file:" + std::to_string(size) + ":" + *hash;
#ifndef _WIN32
            identity += ":exec:" + std::to_string(static_cast<unsigned>(status.permissions() &
                (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec)));
#endif
          }
          else return {{}, Error{ErrorCode::invalid_distribution, "release inventory contains a special filesystem entry"}};
        }
        if (!entries.emplace(name, std::move(identity)).second)
          return {{}, Error{ErrorCode::invalid_distribution, "release inventory contains duplicate logical paths"}};
      }
    }
    return {DistributionTreeObservation{root, std::move(entries), std::move(witnesses)}, {}};
  }
  inline bool distribution_tree_observations_match(const DistributionTreeObservation &observed,
      vix::engine::InputFingerprintSession &fingerprints)
  {
    // Fresh native observations must not reuse a pre-replacement fingerprint.
    for (const auto &[relative, before] : observed.witnesses)
    {
      const auto after = fingerprints.file_observation_identity(relative.empty() ? observed.root : observed.root / relative, false);
      if (!after || *after != before) return false;
    }
    return true;
  }
  inline Result<DistributionTreeObservation> observe_distribution_tree(const std::filesystem::path &root)
  try
  {
    vix::engine::InputFingerprintSession fingerprints;
    std::size_t observationBytes = 0;
    auto observed = observe_distribution_tree_entries(root, fingerprints, observationBytes);
    if (!observed.valid()) return observed;
    if (!distribution_tree_observations_match(*observed.value, fingerprints))
      return {{}, Error{ErrorCode::invalid_distribution, "release tree changed during ownership observation"}};
    return observed;
  }
  catch (const std::filesystem::filesystem_error &)
  { return {{}, Error{ErrorCode::invalid_distribution, "release tree has an unrepresentable or inaccessible filesystem path"}}; }

  // Revalidate a promoted version against freshly authenticated extraction.
  // Both trees share the original combined witness budget and one session.
  inline Result<bool> distribution_trees_match(const std::filesystem::path &expected,
      const std::filesystem::path &actual)
  try
  {
    vix::engine::InputFingerprintSession fingerprints;
    std::size_t observationBytes = 0;
    const auto source = observe_distribution_tree_entries(expected, fingerprints, observationBytes);
    if (!source.valid()) return {{}, source.error};
    const auto installed = observe_distribution_tree_entries(actual, fingerprints, observationBytes);
    if (!installed.valid()) return {{}, installed.error};
    if (!distribution_tree_observations_match(*source.value, fingerprints) ||
        !distribution_tree_observations_match(*installed.value, fingerprints))
      return {{}, Error{ErrorCode::invalid_distribution, "release tree changed during recovery verification"}};
    return {source.value->entries == installed.value->entries, {}};
  }
  catch (const std::filesystem::filesystem_error &)
  { return {{}, Error{ErrorCode::invalid_distribution, "release tree has an unrepresentable or inaccessible filesystem path"}}; }
}
#endif
