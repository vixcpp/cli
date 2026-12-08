#include <vix/cli/commands/fmt/Formatting.hpp>
#include <vix/cli/project/ProjectDiscovery.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/project/native/Validation.hpp>
#include <vix/cli/project/cmake/CMakeFileApi.hpp>
#include <algorithm>
#include <array>
#include <fstream>
#include <set>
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
#ifdef __linux__
#include <sys/xattr.h>
#endif
#endif

namespace vix::cli::formatting
{
  namespace
  {
    bool source(const fs::path &path)
    {
      const std::set<std::string> extensions{".cpp", ".cc",  ".cxx", ".hpp", ".hh",  ".hxx",
                                             ".h",   ".ipp", ".inl", ".ixx", ".cppm"};
      return extensions.contains(path.extension().string());
    }
    bool excluded(const fs::path &path)
    {
      static const std::set<std::string> names{
          ".git",         ".hg",          ".svn",      ".vix",      ".cache",      "build",
          "dist",         "out",          "generated", "vendor",    "third_party", "external",
          "dependencies", "node_modules", "_deps",     "CMakeFiles"};
      const auto name = path.filename().string();
      return names.contains(name) || name.starts_with("cmake-build-");
    }
    bool within(const fs::path &path, const fs::path &root)
    {
      const auto relative = path.lexically_relative(root);
      return !relative.empty() && !relative.is_absolute() && *relative.begin() != "..";
    }
    bool owned(const fs::path &path, const fs::path &root)
    {
      if (!within(path, root))
        return false;
      for (auto parent = path.parent_path(); parent != root; parent = parent.parent_path())
        if (parent.empty() || excluded(parent) || fs::exists(parent / ".git") ||
            fs::exists(parent / "CMakeCache.txt"))
          return false;
      return true;
    }
    void add_file(std::set<fs::path> &files, const fs::path &path)
    {
      files.insert(path);
      if (files.size() > 10000)
        throw std::runtime_error(
            "Formatting selection exceeds 10000 files; select a smaller directory");
    }
    void enumerate(const fs::path &root, std::set<fs::path> &files, bool headersOnly = false)
    {
      no_links(root);
      std::size_t visited = 0;
      for (fs::recursive_directory_iterator it(root), end; it != end; ++it)
      {
        if (++visited > 100000 || it.depth() > 64)
          throw std::runtime_error(
              "Formatting discovery limit exceeded; select a smaller directory");
        const auto path = it->path();
        if (it->is_symlink())
          throw std::runtime_error("Symbolic links are not supported in formatting selections: " +
                                   path.string());
        if (it->is_directory() &&
            (excluded(path) || fs::exists(path / ".git") || fs::exists(path / "CMakeCache.txt")))
        {
          it.disable_recursion_pending();
          continue;
        }
        if (it->is_regular_file() && source(path))
        {
          const auto ext = path.extension().string();
          if (!headersOnly || ext == ".h" || ext == ".hpp" || ext == ".hh" || ext == ".hxx" ||
              ext == ".ipp" || ext == ".inl")
            add_file(files, path);
        }
      }
    }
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
      result.device = before.st_dev;
      result.inode = before.st_ino;
      result.links = before.st_nlink;
      result.mode = before.st_mode;
      result.uid = before.st_uid;
      result.gid = before.st_gid;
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
          before.st_mtime != after.st_mtime || before.st_ctime != after.st_ctime)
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
    if (!fs::is_regular_file(path) || fs::hard_link_count(path) != 1 ||
        fs::file_size(path) > inputLimit)
      throw std::runtime_error("Formatting requires a regular, single-link file of at most 1 MiB");
    Snapshot result;
    result.modified = fs::last_write_time(path);
    std::ifstream input(path, std::ios::binary);
    std::array<char, 8192> buffer{};
    while (input.read(buffer.data(), buffer.size()) || input.gcount())
    {
      if (static_cast<std::size_t>(input.gcount()) > inputLimit - result.bytes.size())
        throw std::runtime_error("Formatting input exceeds limit");
      result.bytes.append(buffer.data(), static_cast<std::size_t>(input.gcount()));
    }
    if (!input.eof() || result.bytes.find('\0') != result.bytes.npos)
      throw std::runtime_error("Source read failed or contains NUL");
    return result;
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
#if !defined(__linux__)
    (void)bytes;
    throw std::runtime_error("Safe formatting replacement is currently supported only on Linux; "
                             "--check remains available");
#else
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
    auto size = ::flistxattr(original.value, nullptr, 0);
    if (size < 0 && errno != ENOTSUP)
      throw std::system_error(errno, std::generic_category());
    if (size > 65536)
      throw std::runtime_error("Source metadata exceeds formatting limit");
    if (size > 0)
    {
      std::string names(static_cast<std::size_t>(size), '\0');
      if (::flistxattr(original.value, names.data(), names.size()) != size)
        throw std::runtime_error("Source metadata changed");
      std::size_t total = 0;
      for (std::size_t offset = 0; offset < names.size();)
      {
        const auto end = names.find('\0', offset);
        if (end == names.npos)
          throw std::runtime_error("Invalid source metadata");
        const char *name = names.c_str() + offset;
        size = ::fgetxattr(original.value, name, nullptr, 0);
        if (size < 0 || static_cast<std::size_t>(size) > inputLimit - total)
          throw std::runtime_error("Unable to preserve bounded source metadata");
        std::string value(static_cast<std::size_t>(size), '\0');
        total += value.size();
        if (::fgetxattr(original.value, name, value.data(), value.size()) != size ||
            ::fsetxattr(output.value, name, value.data(), value.size(), 0) != 0)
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
#endif
  }
  std::vector<fs::path> select(const fs::path &base, const fs::path &operand)
  {
    no_links(base);
    if (!fs::is_directory(base))
      throw std::runtime_error("--dir must name an existing directory");
    std::set<fs::path> files;
    if (!operand.empty())
    {
      no_links(base / operand);
      const auto path = fs::absolute(base / operand).lexically_normal();
      if (fs::is_directory(path))
        enumerate(path, files);
      else if (fs::is_regular_file(path) && source(path))
        add_file(files, path);
      else
        throw std::runtime_error("Select an existing C++ source, header or directory");
    }
    else
    {
      const auto location = project::discover_project(base);
      if (!location.success())
        throw std::runtime_error(
            "Cannot establish project ownership; select a file or directory explicitly");
      const auto root = location.location->root;
      if (location.location->system == project::ProjectSystem::native_vix)
      {
        no_links(root / "vix.toml");
        if (fs::file_size(root / "vix.toml") > inputLimit)
          throw std::runtime_error("Manifest exceeds formatting discovery limit");
        const auto parsed = project::native::parse_native_manifest_file(root / "vix.toml");
        if (!parsed.valid() || !project::native::validate_native_project(*parsed.value).valid())
          throw std::runtime_error(
              "Invalid native manifest; cannot establish formatting ownership");
        for (const auto &target : parsed.value->targets)
        {
          for (const auto &name : target.sources)
          {
            no_links(root / name);
            const auto path = (root / name).lexically_normal();
            if (!owned(path, root))
              continue;
            if (!fs::is_regular_file(path))
              throw std::runtime_error(
                  "Declared source is unavailable; select formatting inputs explicitly");
            if (source(path))
              add_file(files, path);
          }
          for (const auto &include : target.includes)
            for (const auto &name : include.paths)
            {
              no_links(root / name);
              const auto path = (root / name).lexically_normal();
              if (path == root || !owned(path / "owned.hpp", root))
                throw std::runtime_error("Broad or external include ownership is ambiguous; select "
                                         "formatting inputs explicitly");
              enumerate(path, files, true);
            }
        }
      }
      else
      {
        // Reading existing replies only: formatting must never configure a project.
        std::vector<fs::path> builds{root / "build"};
        const auto contexts = root / ".vix" / "build";
        if (fs::is_directory(contexts))
          for (const auto &entry : fs::directory_iterator(contexts))
          {
            if (builds.size() + 2 > 128)
              throw std::runtime_error(
                  "Too many build contexts; select formatting inputs explicitly");
            if (entry.is_directory())
            {
              builds.push_back(entry.path());
              builds.push_back(entry.path() / "backend");
            }
          }
        bool found = false;
        for (const auto &build : builds)
        {
          if (!fs::is_directory(build))
            continue;
          no_links(build);
          const auto reply = build / ".cmake" / "api" / "v1" / "reply";
          if (!fs::is_directory(reply))
            continue;
          no_links(reply);
          std::uintmax_t metadataBytes = 0;
          std::size_t metadataFiles = 0;
          auto latest = fs::file_time_type::min();
          for (const auto &entry : fs::directory_iterator(reply))
          {
            no_links(entry.path());
            if (!entry.is_regular_file())
              continue;
            if (++metadataFiles > 2048 || entry.file_size() > xmlLimit - metadataBytes)
              throw std::runtime_error(
                  "CMake metadata exceeds formatting discovery limits; select explicit inputs");
            metadataBytes += entry.file_size();
            if (entry.path().filename().string().starts_with("index-"))
              latest = std::max(latest, entry.last_write_time());
          }
          if (fs::last_write_time(root / "CMakeLists.txt") > latest)
            continue;
          const auto model = project::cmake::load_cmake_file_api_codemodel(build);
          if (!model.success() || model.codemodel->sourceRoot.lexically_normal() != root)
            continue;
          found = true;
          for (const auto &configuration : model.codemodel->configurations)
            for (const auto &target : configuration.targets)
            {
              if (target.imported || target.generatorProvided)
                continue;
              if (target.sourceDirectory.empty())
                throw std::runtime_error(
                    "CMake reply lacks source ownership; select explicit inputs");
              if (target.sourceDirectory != root)
              {
                if (!target.formattingSources.empty() &&
                    owned(target.sourceDirectory / "owned.cpp", root))
                  throw std::runtime_error(
                      "Nested CMake target ownership requires an explicit formatting selection");
                continue;
              }
              for (const auto &path : target.formattingSources)
                if (owned(path, root) && source(path))
                  add_file(files, path);
            }
        }
        if (!found)
          throw std::runtime_error("No usable configured CMake ownership metadata; select a file "
                                   "or directory explicitly");
      }
    }
    if (files.size() > 10000)
      throw std::runtime_error(
          "Formatting selection exceeds 10000 files; select a smaller directory");
    return {files.begin(), files.end()};
  }
  std::string style(const fs::path &file)
  {
    bool configured = false;
    for (auto directory = file.parent_path(); !directory.empty();
         directory = directory.parent_path())
    {
      for (const auto &name : {".clang-format", "_clang-format"})
        if (fs::exists(directory / name))
        {
          no_links(directory / name);
          if (!fs::is_regular_file(directory / name) ||
              fs::file_size(directory / name) > inputLimit)
            throw std::runtime_error("Formatting configuration exceeds the supported file limit");
          configured = true;
        }
      if (directory == directory.root_path())
        break;
    }
    const std::string base = configured
                                 ? "BasedOnStyle: InheritParentConfig, "
                                 : "BasedOnStyle: LLVM, BreakBeforeBraces: Allman, IndentWidth: 2, "
                                   "NamespaceIndentation: All, ColumnLimit: 100, ";
    return "{" + base +
           "SortIncludes: Never, SortUsingDeclarations: Never, QualifierAlignment: Leave, "
           "InsertBraces: false, RemoveBracesLLVM: false, RemoveParentheses: Leave, "
           "RemoveSemicolon: false, IntegerLiteralSeparator: {Binary: 0, Decimal: 0, Hex: 0}, "
           "BreakStringLiterals: false, FixNamespaceComments: false, ReflowComments: false}";
  }
} // namespace vix::cli::formatting
