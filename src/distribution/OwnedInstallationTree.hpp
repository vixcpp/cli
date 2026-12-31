#ifndef VIX_CLI_DISTRIBUTION_OWNED_INSTALLATION_TREE_HPP
#define VIX_CLI_DISTRIBUTION_OWNED_INSTALLATION_TREE_HPP

#include <vix/cli/distribution/Distribution.hpp>
#include "WindowsJunction.hpp"

namespace vix::cli::distribution::detail
{
  // Only for staging and newly created version trees whose deletion ownership
  // has already been established by the locked installation transaction.
  // Published/reused versions and user caches must not be passed here.
  inline Result<Unit> retire_owned_installation_tree(const std::filesystem::path &root)
  {
#ifdef _WIN32
    namespace fs = std::filesystem;
    std::size_t nodes = 0;
    const auto retire = [&](const auto &self, const fs::path &path, unsigned depth) -> Result<Unit>
    {
      if (++nodes > 100000 || depth > 512)
        return {{}, Error{ErrorCode::staging_failed, "owned installation cleanup exceeds its entry or depth budget"}};
      // Keep each parent open without write/delete sharing until its children
      // have been retired. A directory name cannot be replaced by a junction
      // between admission and traversal. Reparse leaves are never traversed.
      JunctionHandle handle{CreateFileW(path.c_str(), DELETE | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES,
          FILE_SHARE_READ, nullptr, OPEN_EXISTING,
          FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
      const auto reject = []() -> Result<Unit>
      { return {{}, Error{ErrorCode::staging_failed, "owned installation entry could not be retired safely (Windows error " +
          std::to_string(GetLastError()) + ")"}}; };
      if (handle.value == INVALID_HANDLE_VALUE)
      {
        if (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) return {Unit{}, {}};
        return reject();
      }
      FILE_BASIC_INFO basic{};
      BY_HANDLE_FILE_INFORMATION information{};
      if (!GetFileInformationByHandleEx(handle.value, FileBasicInfo, &basic, sizeof(basic)) ||
          !GetFileInformationByHandle(handle.value, &information)) return reject();
      if ((basic.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
          (basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0)
      {
        std::error_code error;
        fs::directory_iterator next{path, error}, end;
        if (error) return {{}, Error{ErrorCode::staging_failed, "owned installation directory could not be enumerated"}};
        while (next != end)
        {
          const auto child = next->path();
          next.increment(error);
          if (error) return {{}, Error{ErrorCode::staging_failed, "owned installation directory changed during cleanup"}};
          const auto result = self(self, child, depth + 1);
          if (!result.valid()) return result;
        }
      }
      else if (information.nNumberOfLinks != 1)
        return {{}, Error{ErrorCode::staging_failed, "owned installation cleanup refuses a hardlinked file"}};
      if ((basic.FileAttributes & FILE_ATTRIBUTE_READONLY) != 0)
      {
        // Change the opened entry itself, including a reparse leaf, never its
        // target. Other attributes and timestamps retain their observed values.
        basic.FileAttributes &= ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY);
        if (basic.FileAttributes == 0) basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
        if (!SetFileInformationByHandle(handle.value, FileBasicInfo, &basic, sizeof(basic))) return reject();
      }
      FILE_DISPOSITION_INFO disposition{};
      disposition.DeleteFile = TRUE;
      if (!SetFileInformationByHandle(handle.value, FileDispositionInfo, &disposition, sizeof(disposition))) return reject();
      return {Unit{}, {}};
    };
    return retire(retire, root, 0);
#else
    std::error_code error;
    std::filesystem::remove_all(root, error);
    if (error) return {{}, Error{ErrorCode::staging_failed, "owned installation staging could not be retired"}};
    return {Unit{}, {}};
#endif
  }
}

#endif
