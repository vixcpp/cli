#include <vix/cli/commands/new/Creation.hpp>
#include <stdexcept>
#include <system_error>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace vix::commands::new_cmd
{
  namespace fs = std::filesystem;
  namespace
  {
    [[noreturn]] void failure(const char *what)
    {
#ifdef _WIN32
      throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), what);
#else
      throw std::system_error(errno, std::generic_category(), what);
#endif
    }
    void component(std::string_view name)
    {
      if (name.empty() || name == "." || name == ".." || name.find_first_of("/\\:") != name.npos)
        throw std::runtime_error("Unsafe creation filename");
    }
  } // namespace
  Creation::Creation(const fs::path &root, bool createParents)
  {
    try
    {
      const auto absolute = fs::absolute(root);
      auto current = absolute.root_path();
      open_directory(current, false);
      for (const auto &part : absolute.relative_path())
      {
        if (part == "." || part.empty())
          continue;
        current /= part;
        open_directory(current, createParents && part != "..");
      }
      root_ = entries_.size() - 1;
    }
    catch (...)
    {
      cleanup();
      throw;
    }
  }
  void Creation::open_directory(const fs::path &path, bool create)
  {
    Entry item;
    item.path = path;
    item.directory = true;
    if (!entries_.empty())
      item.parent = entries_.back().directory ? entries_.back().handle : entries_[root_].handle;
    // Reserve before acquiring native resources.
    entries_.reserve(entries_.size() + 1);
#ifdef _WIN32
    if (create)
    {
      item.created = CreateDirectoryW(path.c_str(), nullptr) != FALSE;
      if (!item.created && GetLastError() != ERROR_ALREADY_EXISTS)
        failure("Cannot create directory");
    }
    HANDLE handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | (item.created ? DELETE : 0),
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
      failure("Cannot open project directory");
    item.handle = reinterpret_cast<std::intptr_t>(handle);
    entries_.push_back(std::move(item));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info))
      failure("Cannot inspect directory");
    if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
      throw std::runtime_error("Linked project directories are unsupported");
#else
    const auto name = item.parent < 0 ? path : path.filename();
    const int parent = item.parent < 0 ? AT_FDCWD : static_cast<int>(item.parent);
    if (create)
    {
      item.created = ::mkdirat(parent, name.c_str(), 0777) == 0;
      if (!item.created && errno != EEXIST)
        failure("Cannot create directory");
    }
    const int handle =
        ::openat(parent, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (handle < 0)
      failure("Cannot open project directory");
    item.handle = handle;
    entries_.push_back(std::move(item));
#endif
  }
  void Creation::finish()
  {
#ifndef _WIN32
    for (const auto &item : entries_)
    {
      if (item.parent < 0)
        continue;
      struct stat held
      {
      }, current{};
      if (::fstat(static_cast<int>(item.handle), &held) != 0 ||
          ::fstatat(static_cast<int>(item.parent), item.path.filename().c_str(), &current,
                    AT_SYMLINK_NOFOLLOW) != 0 ||
          held.st_dev != current.st_dev || held.st_ino != current.st_ino)
        throw std::runtime_error("Project destination changed during creation");
    }
#endif
    complete_ = true;
  }
  Creation::~Creation()
  {
    cleanup();
  }
  void Creation::cleanup() noexcept
  {
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it)
    {
#ifdef _WIN32
      const auto handle = reinterpret_cast<HANDLE>(it->handle);
      if (!complete_ && it->created)
      {
        FILE_DISPOSITION_INFO disposition{TRUE};
        SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof(disposition));
      }
      CloseHandle(handle);
#else
      const int handle = static_cast<int>(it->handle);
      if (!complete_ && it->created && it->parent >= 0)
      {
        struct stat held
        {
        }, current{};
        bool ours = ::fstat(handle, &held) == 0 &&
                    ::fstatat(static_cast<int>(it->parent), it->path.filename().c_str(), &current,
                              AT_SYMLINK_NOFOLLOW) == 0 &&
                    held.st_dev == current.st_dev && held.st_ino == current.st_ino;
        if (ours && !it->directory)
        {
          // Do not delete an exclusively-created file subsequently edited by someone else.
          char buffer[256];
          std::size_t offset = 0;
          ours = held.st_size >= 0 && static_cast<std::uintmax_t>(held.st_size) == it->bytes.size();
          while (ours && offset < it->bytes.size())
          {
            const auto n = ::pread(handle, buffer, sizeof(buffer), static_cast<off_t>(offset));
            if (n < 0 && errno == EINTR)
              continue;
            if (n <= 0 || static_cast<std::size_t>(n) > it->bytes.size() - offset ||
                it->bytes.compare(offset, static_cast<std::size_t>(n), buffer,
                                  static_cast<std::size_t>(n)) != 0)
              ours = false;
            else
              offset += static_cast<std::size_t>(n);
          }
        }
        if (ours)
          ::unlinkat(static_cast<int>(it->parent), it->path.filename().c_str(),
                     it->directory ? AT_REMOVEDIR : 0);
      }
      ::close(handle);
#endif
    }
    entries_.clear();
  }
  bool Creation::exists(std::string_view name) const
  {
    component(name);
#ifdef _WIN32
    const auto attributes = GetFileAttributesW((entries_[root_].path / name).c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES)
      return true;
    if (GetLastError() != ERROR_FILE_NOT_FOUND)
      failure("Cannot inspect project authority");
    return false;
#else
    struct stat info
    {
    };
    if (::fstatat(static_cast<int>(entries_[root_].handle), std::string(name).c_str(), &info,
                  AT_SYMLINK_NOFOLLOW) == 0)
      return true;
    if (errno != ENOENT)
      failure("Cannot inspect project authority");
    return false;
#endif
  }
  bool Creation::empty() const
  {
#ifdef _WIN32
    return fs::is_empty(entries_[root_].path);
#else
    const int fd =
        ::openat(static_cast<int>(entries_[root_].handle), ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0)
      failure("Cannot inspect destination");
    DIR *directory = ::fdopendir(fd);
    if (!directory)
    {
      ::close(fd);
      failure("Cannot inspect destination");
    }
    bool result = true;
    errno = 0;
    while (auto entry = ::readdir(directory))
      if (std::string_view(entry->d_name) != "." && std::string_view(entry->d_name) != "..")
      {
        result = false;
        break;
      }
    const int error = errno;
    ::closedir(directory);
    if (error)
    {
      errno = error;
      failure("Cannot enumerate destination");
    }
    return result;
#endif
  }
  void Creation::directory(std::string_view name)
  {
    component(name);
    if (exists(name))
      throw std::runtime_error("Creation destination already exists: " + std::string(name));
    open_directory(entries_[root_].path / name, true);
    if (!entries_.back().created)
      throw std::runtime_error("Creation destination appeared concurrently");
  }
  void Creation::write(std::string_view name, std::string_view bytes)
  {
    component(name);
    Entry item;
    item.path =
        entries_.back().directory ? entries_.back().path / name : entries_[root_].path / name;
    item.parent = entries_.back().directory ? entries_.back().handle : entries_[root_].handle;
    item.created = true;
    item.bytes.reserve(bytes.size());
    entries_.reserve(entries_.size() + 1);
#ifdef _WIN32
    HANDLE handle = CreateFileW(item.path.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE,
                                FILE_SHARE_READ, nullptr, CREATE_NEW,
                                FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
      failure("Cannot exclusively create project file");
    item.handle = reinterpret_cast<std::intptr_t>(handle);
#else
    const int handle = ::openat(static_cast<int>(item.parent), std::string(name).c_str(),
                                O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
    if (handle < 0)
      failure("Cannot exclusively create project file");
    item.handle = handle;
#endif
    entries_.push_back(std::move(item));
    while (!bytes.empty())
    {
#ifdef _WIN32
      DWORD count{};
      if (!WriteFile(handle, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
          !count)
        failure("Cannot write project file");
#else
      const auto count = ::write(handle, bytes.data(), bytes.size());
      if (count < 0 && errno == EINTR)
        continue;
      if (count <= 0)
        failure("Cannot write project file");
#endif
      entries_.back().bytes.append(bytes.data(), static_cast<std::size_t>(count));
      bytes.remove_prefix(static_cast<std::size_t>(count));
    }
#ifdef _WIN32
    if (!FlushFileBuffers(handle))
      failure("Cannot flush project file");
#else
    if (::fsync(handle) != 0)
      failure("Cannot flush project file");
#endif
  }
} // namespace vix::commands::new_cmd
