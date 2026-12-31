#ifndef VIX_CLI_DISTRIBUTION_WINDOWS_JUNCTION_HPP
#define VIX_CLI_DISTRIBUTION_WINDOWS_JUNCTION_HPP

#include "JunctionData.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <array>

namespace vix::cli::distribution::detail
{
  struct JunctionHandle
  {
    HANDLE value{INVALID_HANDLE_VALUE};
    explicit JunctionHandle(HANDLE handle) : value(handle) {}
    JunctionHandle(const JunctionHandle &) = delete;
    JunctionHandle &operator=(const JunctionHandle &) = delete;
    void close() noexcept
    {
      if (value != INVALID_HANDLE_VALUE) { CloseHandle(value); value = INVALID_HANDLE_VALUE; }
    }
    ~JunctionHandle() { close(); }
  };

  inline Result<std::filesystem::path> junction_handle_target(HANDLE handle)
  {
    std::array<unsigned char, 16 * 1024> bytes{};
    DWORD count = 0;
    if (!DeviceIoControl(handle, FSCTL_GET_REPARSE_POINT, nullptr, 0,
          bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr))
      return {{}, Error{ErrorCode::activation_failed, "managed Windows directory pointer could not be inspected (Windows error " +
          std::to_string(GetLastError()) + ")"}};
    if (count > bytes.size())
      return {{}, Error{ErrorCode::activation_failed, "Windows directory pointer query returned an inconsistent byte count"}};
    const auto decoded = junction_target(std::span<const unsigned char>{bytes.data(), count});
    if (!decoded.valid()) return {{}, decoded.error};
    return {std::filesystem::path{*decoded.value}, {}};
  }

  inline Result<std::optional<std::filesystem::path>> read_junction(const std::filesystem::path &path)
  {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
    {
      const auto error = GetLastError();
      if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
        return {std::optional<std::filesystem::path>{}, {}};
      return {{}, Error{ErrorCode::activation_failed, "managed Windows directory pointer is inaccessible (Windows error " +
          std::to_string(error) + ")"}};
    }
    if ((attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
        (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
      return {{}, Error{ErrorCode::activation_failed, "refusing an unrelated directory at the managed Windows pointer"}};
    JunctionHandle handle{CreateFileW(path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    if (handle.value == INVALID_HANDLE_VALUE)
      return {{}, Error{ErrorCode::activation_failed, "managed Windows directory pointer could not be opened safely (Windows error " +
          std::to_string(GetLastError()) + ")"}};
    const auto target = junction_handle_target(handle.value);
    if (!target.valid()) return {{}, target.error};
    return {std::optional<std::filesystem::path>{*target.value}, {}};
  }

  // Replace one mount-point record while holding the installation lock. The
  // current name is never deleted before a new target is ready. This is one
  // filesystem metadata operation, not a transaction over provider/system data.
  inline Result<Unit> replace_junction(const std::filesystem::path &path,
      const std::filesystem::path &target, const std::optional<std::filesystem::path> &expected)
  {
    auto nativeTarget = target;
    nativeTarget.make_preferred();
    const auto encoded = junction_data(nativeTarget.u16string());
    if (!encoded.valid()) return {{}, encoded.error};
    const auto old = read_junction(path);
    if (!old.valid()) return {{}, old.error};
    if (*old.value != expected)
      return {{}, Error{ErrorCode::activation_failed, "managed Windows directory pointer changed before replacement"}};
    std::error_code error;
    bool created = false;
    if (!expected)
    {
      created = std::filesystem::create_directory(path, error);
      if (!created || error)
        return {{}, Error{ErrorCode::activation_failed, "new managed Windows pointer directory could not be claimed"}};
    }
    JunctionHandle handle{CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
    const auto abort = [&](std::string message) -> Result<Unit>
    {
      handle.close();
      // RemoveDirectory retires only this newly claimed directory/reparse
      // entry; it never traverses or removes the referenced version tree.
      if (created) RemoveDirectoryW(path.c_str());
      return {{}, Error{ErrorCode::activation_failed, std::move(message)}};
    };
    if (handle.value == INVALID_HANDLE_VALUE)
      return abort("managed Windows directory pointer could not be opened for replacement (Windows error " +
          std::to_string(GetLastError()) + ")");
    BY_HANDLE_FILE_INFORMATION information{};
    if (!GetFileInformationByHandle(handle.value, &information) ||
        (information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
      return abort("managed Windows directory pointer has an inconsistent filesystem type");
    if (created)
    {
      if ((information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
      {
        created = false; // An unrelated replacement is never ours to retire.
        return abort("new managed Windows pointer was replaced unexpectedly");
      }
    }
    else
    {
      const auto observed = junction_handle_target(handle.value);
      if (!observed.valid() || *observed.value != *expected)
        return abort("managed Windows directory pointer changed before publication");
    }
    DWORD count = 0;
    if (!DeviceIoControl(handle.value, FSCTL_SET_REPARSE_POINT,
          const_cast<unsigned char *>(encoded.value->data()), static_cast<DWORD>(encoded.value->size()),
          nullptr, 0, &count, nullptr))
      return abort("the Windows filesystem declined managed directory activation; check permissions and local filesystem support (Windows error " +
          std::to_string(GetLastError()) + ")");
    const auto published = junction_handle_target(handle.value);
    if (!published.valid() || *published.value != nativeTarget)
      return abort("managed Windows directory pointer did not publish the requested target");
    return {Unit{}, {}};
  }

  inline Result<Unit> remove_junction(const std::filesystem::path &path,
      const std::filesystem::path &expected)
  {
    const auto target = read_junction(path);
    if (!target.valid()) return {{}, target.error};
    if (!target.value->has_value()) return {Unit{}, {}};
    if (**target.value != expected)
      return {{}, Error{ErrorCode::rollback_failed, "managed Windows directory pointer changed before retirement"}};
    if (!RemoveDirectoryW(path.c_str()))
      return {{}, Error{ErrorCode::rollback_failed, "managed Windows directory pointer could not be retired (Windows error " +
          std::to_string(GetLastError()) + ")"}};
    return {Unit{}, {}};
  }
}
#endif

#endif
