#include <vix/cli/commands/fmt/Formatting.hpp>
#include <array>
#include <stdexcept>
#include <system_error>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__linux__) || defined(__APPLE__)
#include <sys/xattr.h>
#endif
#ifdef __APPLE__
#include <sys/acl.h>
#endif
#endif

namespace vix::cli::formatting
{
  namespace
  {
#ifdef _WIN32
    [[noreturn]] void windows_error(const char *operation)
    {
      throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
    }
    struct Handle
    {
      HANDLE value{INVALID_HANDLE_VALUE};
      explicit Handle(HANDLE handle) : value(handle)
      {
        if (value == INVALID_HANDLE_VALUE)
          windows_error("Formatting file access failed");
      }
      ~Handle()
      {
        if (value != INVALID_HANDLE_VALUE)
          CloseHandle(value);
      }
      Handle(const Handle &) = delete;
      Handle &operator=(const Handle &) = delete;
    };
    HANDLE open_source(const fs::path &path)
    {
      return CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                         OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    }
    Snapshot read_handle(HANDLE handle)
    {
      BY_HANDLE_FILE_INFORMATION info{};
      FILE_BASIC_INFO basic{};
      if (!GetFileInformationByHandle(handle, &info) ||
          !GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic)))
        windows_error("Formatting identity query failed");
      if (GetFileType(handle) != FILE_TYPE_DISK || info.nNumberOfLinks != 1 ||
          (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
          info.nFileSizeHigh || info.nFileSizeLow > inputLimit)
        throw std::runtime_error(
            "Formatting requires a regular, single-link file of at most 1 MiB");
      Snapshot result;
      result.device = info.dwVolumeSerialNumber;
      result.inode = (static_cast<std::uintmax_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
      result.links = info.nNumberOfLinks;
      result.mode = info.dwFileAttributes;
      result.changedSeconds = basic.ChangeTime.QuadPart;
      result.changedNanoseconds = basic.LastWriteTime.QuadPart;
      std::array<char, 8192> buffer{};
      for (;;)
      {
        DWORD count{};
        if (!ReadFile(handle, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr))
          windows_error("Formatting read failed");
        if (!count)
          break;
        if (count > inputLimit - result.bytes.size())
          throw std::runtime_error("Formatting input exceeds 1 MiB");
        result.bytes.append(buffer.data(), count);
      }
      FILE_BASIC_INFO after{};
      if (!GetFileInformationByHandleEx(handle, FileBasicInfo, &after, sizeof(after)))
        windows_error("Formatting identity query failed");
      if (basic.ChangeTime.QuadPart != after.ChangeTime.QuadPart ||
          basic.LastWriteTime.QuadPart != after.LastWriteTime.QuadPart ||
          basic.FileAttributes != after.FileAttributes || result.bytes.size() != info.nFileSizeLow)
        throw std::runtime_error("Source changed while reading");
      if (result.bytes.find('\0') != result.bytes.npos)
        throw std::runtime_error("NUL-containing source is unsupported");
      return result;
    }
    // Pin ancestor directories against rename/deletion while replacement is in progress.
    struct Ancestors
    {
      std::vector<HANDLE> handles;
      ~Ancestors()
      {
        for (auto handle : handles)
          CloseHandle(handle);
      }
      void lock(const fs::path &path)
      {
        for (auto current = path.parent_path(); !current.empty(); current = current.parent_path())
        {
          Handle handle(CreateFileW(
              current.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
              OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
          BY_HANDLE_FILE_INFORMATION info{};
          if (!GetFileInformationByHandle(handle.value, &info))
            windows_error("Formatting ancestor query failed");
          if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
              (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("Unsafe formatting ancestor");
          handles.push_back(handle.value);
          handle.value = INVALID_HANDLE_VALUE;
          if (current == current.root_path())
            break;
        }
      }
    };
    void windows_commit(const fs::path &path, const Snapshot &before, std::string_view bytes)
    {
      if (before.mode &
          (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_ENCRYPTED | FILE_ATTRIBUTE_COMPRESSED |
           FILE_ATTRIBUTE_SPARSE_FILE | FILE_ATTRIBUTE_OFFLINE))
        throw std::runtime_error("Read-only or special-storage source cannot be safely replaced");
      Ancestors ancestors;
      ancestors.lock(path);
      Handle original(open_source(path)); // deny concurrent writers until replacement finishes
      const auto held = read_handle(original.value);
      if (held.device != before.device || held.inode != before.inode ||
          held.bytes != before.bytes || held.changedSeconds != before.changedSeconds ||
          held.changedNanoseconds != before.changedNanoseconds || held.mode != before.mode)
        throw std::runtime_error("Source changed during formatting; no replacement committed");
      // Alternate streams can be arbitrarily large. Reject rather than merge them without a bound.
      WIN32_FIND_STREAM_DATA stream{};
      HANDLE search = FindFirstStreamW(path.c_str(), FindStreamInfoStandard, &stream, 0);
      if (search == INVALID_HANDLE_VALUE)
        windows_error("Formatting stream inspection failed");
      const bool unnamed = std::wstring_view(stream.cStreamName) == L"::$DATA";
      const bool additional = FindNextStreamW(search, &stream) != FALSE;
      const DWORD streamError = GetLastError();
      FindClose(search);
      if (!unnamed || additional || streamError != ERROR_HANDLE_EOF)
        throw std::runtime_error("Alternate or uninspectable streams cannot be safely replaced");
      fs::path directory;
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        directory = path.parent_path() / (".vix-format-" + std::to_string(GetCurrentProcessId()) +
                                          "-" + std::to_string(attempt));
        if (CreateDirectoryW(directory.c_str(), nullptr))
          break;
        if (GetLastError() != ERROR_ALREADY_EXISTS)
          windows_error("Formatting staging directory failed");
        directory.clear();
      }
      if (directory.empty())
        throw std::runtime_error("Formatting staging names exhausted");
      const auto temporary = directory / "replacement";
      const auto backup = directory / "original";
      struct Cleanup
      {
        fs::path directory, temporary, backup;
        bool keepBackup{false};
        ~Cleanup()
        {
          DeleteFileW(temporary.c_str());
          if (!keepBackup)
            DeleteFileW(backup.c_str());
          RemoveDirectoryW(directory.c_str());
        }
      } cleanup{directory, temporary, backup};
      {
        Handle output(CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
        while (!bytes.empty())
        {
          DWORD written{};
          if (!WriteFile(output.value, bytes.data(), static_cast<DWORD>(bytes.size()), &written,
                         nullptr) ||
              !written)
            windows_error("Formatting write failed");
          bytes.remove_prefix(written);
        }
        if (!FlushFileBuffers(output.value))
          windows_error("Formatting flush failed");
      }
      // Preserve owner/group/DACL before publication, with a bounded security descriptor.
      constexpr SECURITY_INFORMATION security =
          OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
      DWORD needed{};
      GetKernelObjectSecurity(original.value, security, nullptr, 0, &needed);
      if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || needed == 0 || needed > inputLimit)
        throw std::runtime_error("Unable to preserve bounded source security metadata");
      std::vector<unsigned char> descriptor(needed);
      if (!GetKernelObjectSecurity(original.value, security, descriptor.data(), needed, &needed))
        windows_error("Formatting security metadata read failed");
      if (!SetFileSecurityW(temporary.c_str(), security, descriptor.data()))
        windows_error("Formatting security metadata preservation failed");
      // Preserve ordinary DOS attributes; ReplaceFile also merges creation time and DACL.
      if (!SetFileAttributesW(temporary.c_str(), static_cast<DWORD>(before.mode)))
        windows_error("Formatting attributes failed");
      verify(path, before);
      // Do not ignore metadata merge errors. A backup makes partial rename failure recoverable.
      if (!ReplaceFileW(path.c_str(), temporary.c_str(), backup.c_str(), 0, nullptr, nullptr))
      {
        const DWORD error = GetLastError();
        if (error == ERROR_UNABLE_TO_MOVE_REPLACEMENT_2)
        {
          cleanup.keepBackup = true;
          // No replacement of a newly-created destination during recovery.
          if (!MoveFileExW(backup.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error(
                "Formatting replacement failed; original retained for recovery at " +
                backup.string());
          cleanup.keepBackup = false;
        }
        throw std::system_error(static_cast<int>(error), std::system_category(),
                                "Formatting replacement failed");
      }
      if (!DeleteFileW(backup.c_str()))
      {
        cleanup.keepBackup = true;
        throw std::runtime_error("Source replaced, but original backup cleanup failed at " +
                                 backup.string());
      }
    }
#endif

#if defined(__linux__) || defined(__APPLE__)
    ssize_t list_attributes(int fd, char *names, std::size_t size)
    {
#ifdef __APPLE__
      return ::flistxattr(fd, names, size, 0);
#else
      return ::flistxattr(fd, names, size);
#endif
    }
    ssize_t get_attribute(int fd, const char *name, void *value, std::size_t size)
    {
#ifdef __APPLE__
      return ::fgetxattr(fd, name, value, size, 0, 0);
#else
      return ::fgetxattr(fd, name, value, size);
#endif
    }
    int set_attribute(int fd, const char *name, const void *value, std::size_t size)
    {
#ifdef __APPLE__
      return ::fsetxattr(fd, name, value, size, 0, 0);
#else
      return ::fsetxattr(fd, name, value, size, 0);
#endif
    }
#endif
#ifndef _WIN32
    struct Descriptor
    {
      int value{-1};
      explicit Descriptor(int fd) : value(fd)
      {
        if (fd < 0)
          throw std::system_error(errno, std::generic_category(), "Formatting file access failed");
      }
      ~Descriptor()
      {
        if (value >= 0)
          ::close(value);
      }
      Descriptor(const Descriptor &) = delete;
      Descriptor &operator=(const Descriptor &) = delete;
    };
    int parent_descriptor(const fs::path &path)
    {
      Descriptor current(::open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
      for (const auto &component : path.parent_path().relative_path())
      {
        if (component == ".")
          continue;
        if (component == "..")
          throw std::runtime_error("Unnormalized formatting path");
        const int next = ::openat(current.value, component.c_str(),
                                  O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (next < 0)
          throw std::system_error(errno, std::generic_category(),
                                  "Formatting ancestor access failed");
        ::close(current.value);
        current.value = next;
      }
      const int result = current.value;
      current.value = -1;
      return result;
    }
    Snapshot read_descriptor(int fd)
    {
      struct stat before
      {
      }, after{};
      if (::fstat(fd, &before) != 0)
        throw std::system_error(errno, std::generic_category());
      if (!S_ISREG(before.st_mode) || before.st_nlink != 1 || before.st_size < 0 ||
          static_cast<std::uintmax_t>(before.st_size) > inputLimit)
        throw std::runtime_error(
            "Formatting requires a regular, single-link file of at most 1 MiB");
      Snapshot result;
      result.device = static_cast<std::uintmax_t>(before.st_dev);
      result.inode = static_cast<std::uintmax_t>(before.st_ino);
      result.links = static_cast<std::uintmax_t>(before.st_nlink);
      result.mode = static_cast<std::uintmax_t>(before.st_mode);
      result.uid = static_cast<std::uintmax_t>(before.st_uid);
      result.gid = static_cast<std::uintmax_t>(before.st_gid);
#ifdef __APPLE__
      result.changedSeconds = before.st_ctimespec.tv_sec;
      result.changedNanoseconds = before.st_ctimespec.tv_nsec;
#else
      result.changedSeconds = before.st_ctim.tv_sec;
      result.changedNanoseconds = before.st_ctim.tv_nsec;
#endif
      std::array<char, 8192> buffer{};
      for (;;)
      {
        const auto count = ::read(fd, buffer.data(), buffer.size());
        if (count < 0 && errno == EINTR)
          continue;
        if (count < 0)
          throw std::system_error(errno, std::generic_category());
        if (!count)
          break;
        if (static_cast<std::size_t>(count) > inputLimit - result.bytes.size())
          throw std::runtime_error("Formatting input exceeds 1 MiB");
        result.bytes.append(buffer.data(), static_cast<std::size_t>(count));
      }
      if (::fstat(fd, &after) != 0 || before.st_size != after.st_size ||
          before.st_mtime != after.st_mtime || before.st_ctime != after.st_ctime
#ifdef __APPLE__
          || before.st_mtimespec.tv_nsec != after.st_mtimespec.tv_nsec ||
          before.st_ctimespec.tv_nsec != after.st_ctimespec.tv_nsec
#else
          || before.st_mtim.tv_nsec != after.st_mtim.tv_nsec ||
          before.st_ctim.tv_nsec != after.st_ctim.tv_nsec
#endif
      )
        throw std::runtime_error("Source changed while reading");
      if (result.bytes.find('\0') != result.bytes.npos)
        throw std::runtime_error("NUL-containing source is unsupported");
      return result;
    }
#endif
  } // namespace
  void no_links(const fs::path &path)
  {
    for (auto current = fs::absolute(path); !current.empty(); current = current.parent_path())
    {
#ifdef _WIN32
      const auto attributes = GetFileAttributesW(current.c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES)
        windows_error("Formatting path inspection failed");
      if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("Reparse points are not supported in formatting paths");
#endif
      if (fs::is_symlink(fs::symlink_status(current)))
        throw std::runtime_error("Symbolic links are not supported: " + current.string());
      if (current == current.root_path())
        break;
    }
  }
  Snapshot snapshot(const fs::path &path)
  {
    no_links(path);
#ifndef _WIN32
    Descriptor parent(parent_descriptor(path));
    Descriptor file(::openat(parent.value, path.filename().c_str(),
                             O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
    return read_descriptor(file.value);
#else
    if (path.relative_path().wstring().find(L':') != std::wstring::npos)
      throw std::runtime_error("Alternate stream paths are unsupported");
    Handle file(open_source(path));
    return read_handle(file.value);
#endif
  }
  void verify(const fs::path &path, const Snapshot &before)
  {
    const auto now = snapshot(path);
    if (now.bytes != before.bytes || now.device != before.device || now.inode != before.inode ||
        now.changedSeconds != before.changedSeconds ||
        now.changedNanoseconds != before.changedNanoseconds || now.modified != before.modified ||
        now.mode != before.mode || now.uid != before.uid || now.gid != before.gid)
      throw std::runtime_error("Source changed during formatting; no replacement committed");
  }
  void commit(const fs::path &path, const Snapshot &before, std::string_view bytes)
  {
    verify(path, before);
    if (bytes.size() > outputLimit)
      throw std::runtime_error("Formatting output exceeds limit");
    if (bytes == before.bytes)
      return;
#ifdef _WIN32
    windows_commit(path, before, bytes);
#elif defined(__linux__) || defined(__APPLE__)
    if ((before.mode & 0222) == 0 || before.uid != ::getuid())
      throw std::runtime_error("Refusing to replace a read-only or differently-owned source");
    Descriptor parent(parent_descriptor(path));
    Descriptor original(
        ::openat(parent.value, path.filename().c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    std::string temporary;
    int tempFd = -1;
    for (unsigned attempt = 0; attempt < 100 && tempFd < 0; ++attempt)
    {
      temporary = ".vix-format-" + std::to_string(::getpid()) + "-" + std::to_string(attempt);
      tempFd = ::openat(parent.value, temporary.c_str(),
                        O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
      if (tempFd < 0 && errno != EEXIST)
        throw std::system_error(errno, std::generic_category());
    }
    Descriptor output(tempFd);
    struct Cleanup
    {
      int parent;
      const std::string &name;
      ~Cleanup()
      {
        ::unlinkat(parent, name.c_str(), 0);
      }
    } cleanup{parent.value, temporary};
    while (!bytes.empty())
    {
      const auto count = ::write(output.value, bytes.data(), bytes.size());
      if (count < 0 && errno == EINTR)
        continue;
      if (count <= 0)
        throw std::system_error(errno, std::generic_category(), "Formatting write failed");
      bytes.remove_prefix(static_cast<std::size_t>(count));
    }
    if (::fchown(output.value, static_cast<uid_t>(before.uid), static_cast<gid_t>(before.gid)) !=
            0 ||
        ::fchmod(output.value, static_cast<mode_t>(before.mode & 07777)) != 0)
      throw std::system_error(errno, std::generic_category());
#ifdef __APPLE__
    struct stat metadata
    {
    };
    if (::fstat(original.value, &metadata) != 0)
      throw std::system_error(errno, std::generic_category());
    // Immutable/append and other filesystem flags need explicit handling, never discard them.
    if (metadata.st_flags != 0)
      throw std::runtime_error("Flagged macOS sources cannot be safely replaced");
    acl_t acl = ::acl_get_fd(original.value);
    if (!acl)
      throw std::system_error(errno, std::generic_category(), "Formatting ACL read failed");
    struct AclCleanup
    {
      acl_t value;
      ~AclCleanup()
      {
        ::acl_free(value);
      }
    } aclCleanup{acl};
    const auto aclBytes = ::acl_size(acl);
    if (aclBytes < 0 || static_cast<std::uintmax_t>(aclBytes) > inputLimit ||
        ::acl_set_fd(output.value, acl) != 0)
      throw std::runtime_error("Unable to preserve bounded source ACL");
#endif
    auto size = list_attributes(original.value, nullptr, 0);
    if (size < 0 && errno != ENOTSUP)
      throw std::system_error(errno, std::generic_category());
    if (size > 65536)
      throw std::runtime_error("Source metadata exceeds formatting limit");
    if (size > 0)
    {
      std::string names(static_cast<std::size_t>(size), '\0');
      if (list_attributes(original.value, names.data(), names.size()) != size)
        throw std::runtime_error("Source metadata changed");
      std::size_t total = 0;
      for (std::size_t offset = 0; offset < names.size();)
      {
        const auto end = names.find('\0', offset);
        if (end == names.npos)
          throw std::runtime_error("Invalid source metadata");
        const char *name = names.c_str() + offset;
        size = get_attribute(original.value, name, nullptr, 0);
        if (size < 0 || static_cast<std::size_t>(size) > inputLimit - total)
          throw std::runtime_error("Unable to preserve bounded source metadata");
        std::string value(static_cast<std::size_t>(size), '\0');
        total += value.size();
        if (get_attribute(original.value, name, value.data(), value.size()) != size ||
            set_attribute(output.value, name, value.data(), value.size()) != 0)
          throw std::runtime_error("Unable to preserve source metadata");
        offset = end + 1;
      }
    }
    if (::fsync(output.value) != 0)
      throw std::system_error(errno, std::generic_category());
    verify(path, before);
    struct stat current
    {
    }, held{};
    if (::fstat(original.value, &held) != 0 ||
        ::fstatat(parent.value, path.filename().c_str(), &current, AT_SYMLINK_NOFOLLOW) != 0 ||
        held.st_ino != current.st_ino || held.st_dev != current.st_dev || current.st_nlink != 1)
      throw std::runtime_error("Formatting destination identity changed");
    if (::renameat(parent.value, temporary.c_str(), parent.value, path.filename().c_str()) != 0)
      throw std::system_error(errno, std::generic_category(), "Formatting replacement failed");
#else
    throw std::runtime_error("Safe formatting replacement is unsupported on this platform");
#endif
  }
} // namespace vix::cli::formatting
