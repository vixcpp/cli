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
  // Revalidate an already promoted version against a newly authenticated and
  // extracted release. This is an installation recovery comparison, not a
  // second cache or the canonical Registry package representation.
  inline Result<bool> distribution_trees_match(const std::filesystem::path &expected,
      const std::filesystem::path &actual)
  try
  {
    namespace fs = std::filesystem;
    using Inventory = std::map<std::string, std::string>;
    const auto reject = [](std::string message) -> Result<bool>
    { return {{}, Error{ErrorCode::invalid_distribution, std::move(message)}}; };
    vix::engine::InputFingerprintSession fingerprints;
    using Witnesses = std::vector<std::pair<fs::path, std::string>>;
    Witnesses expectedObservations, actualObservations;
    std::size_t observationBytes = 0;
    const auto observe = [&](Witnesses &witnesses, const fs::path &root, const fs::path &path)
    {
      const auto identity = fingerprints.file_observation_identity(path, false);
      if (!identity || identity->size() > 64u * 1024u * 1024u - observationBytes) return false;
      observationBytes += identity->size();
      witnesses.emplace_back(path == root ? fs::path{} : path.lexically_relative(root), *identity);
      return true;
    };
    const auto inventory = [&](const fs::path &root, Witnesses &witnesses) -> Result<Inventory>
    {
      Inventory entries;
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
      return {std::move(entries), {}};
    };
    const auto source = inventory(expected, expectedObservations);
    if (!source.valid()) return {{}, source.error};
    const auto installed = inventory(actual, actualObservations);
    if (!installed.valid()) return {{}, installed.error};
    // Native observations are always fresh; no retained fingerprint may mask
    // an entry replaced while the two inventories were being compared.
    const auto unchanged = [&](const fs::path &root, const Witnesses &witnesses)
    {
      for (const auto &[relative, before] : witnesses)
      {
        const auto after = fingerprints.file_observation_identity(relative.empty() ? root : root / relative, false);
        if (!after || *after != before) return false;
      }
      return true;
    };
    if (!unchanged(expected, expectedObservations) || !unchanged(actual, actualObservations))
      return reject("release tree changed during recovery verification");
    return {*source.value == *installed.value, {}};
  }
  catch (const std::filesystem::filesystem_error &)
  {
    return {{}, Error{ErrorCode::invalid_distribution, "release tree has an unrepresentable or inaccessible filesystem path"}};
  }
}

#endif
