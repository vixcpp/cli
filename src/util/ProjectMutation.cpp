#include <vix/cli/util/ProjectMutation.hpp>
#include <atomic>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <system_error>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif
namespace vix::cli::util
{
  namespace fs = std::filesystem;
  namespace
  {
    std::atomic<unsigned long> sequence{0};
    constexpr std::size_t limit = 16 * 1024 * 1024;
    std::string token()
    {
#ifdef _WIN32
      const auto process = GetCurrentProcessId();
#else
      const auto process = ::getpid();
#endif
      return std::to_string(process) + "-" + std::to_string(++sequence);
    }
    bool safe_path(const fs::path &root, const fs::path &path)
    {
      const auto relative = path.lexically_relative(root);
      if (relative.empty() || relative.is_absolute())
        return false;
      for (const auto &part : relative)
        if (part == "..")
          return false;
      for (auto current = path; !current.empty(); current = current.parent_path())
      {
        std::error_code ec;
        const auto status = fs::symlink_status(current, ec);
        if (ec && ec != std::errc::no_such_file_or_directory)
          return false;
        if (fs::is_symlink(status))
          return false;
#ifdef _WIN32
        const auto attributes = GetFileAttributesW(current.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
          return false;
#endif
        if (current == current.root_path())
          break;
      }
      return true;
    }
    std::optional<std::string> read_bytes(const fs::path &path)
    {
      std::error_code ec;
      if (!fs::exists(path, ec))
      {
        if (ec)
          throw std::runtime_error("cannot inspect transaction file");
        return {};
      }
      if (!fs::is_regular_file(path) || fs::hard_link_count(path) != 1 ||
          fs::file_size(path) > limit)
        throw std::runtime_error("transaction requires bounded regular single-link files");
      std::ifstream input(path, std::ios::binary);
      std::string bytes;
      char buffer[4096];
      while (input.read(buffer, sizeof(buffer)) || input.gcount())
      {
        if (static_cast<std::size_t>(input.gcount()) > limit - bytes.size())
          throw std::runtime_error("transaction file exceeds limit");
        bytes.append(buffer, static_cast<std::size_t>(input.gcount()));
      }
      if (!input.eof())
        throw std::runtime_error("cannot read transaction file");
      return bytes;
    }
    bool write_new(const fs::path &path, std::string_view bytes)
    {
#ifdef _WIN32
      HANDLE fd = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
      if (fd == INVALID_HANDLE_VALUE)
        return false;
      bool ok = true;
      while (!bytes.empty())
      {
        DWORD count{};
        if (!WriteFile(fd, bytes.data(), static_cast<DWORD>(bytes.size()), &count, nullptr) ||
            !count)
        {
          ok = false;
          break;
        }
        bytes.remove_prefix(count);
      }
      if (ok)
        ok = FlushFileBuffers(fd) != FALSE;
      if (!CloseHandle(fd))
        ok = false;
#else
      const int fd =
          ::open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
      if (fd < 0)
        return false;
      bool ok = true;
      while (!bytes.empty())
      {
        const auto count = ::write(fd, bytes.data(), bytes.size());
        if (count < 0 && errno == EINTR)
          continue;
        if (count <= 0)
        {
          ok = false;
          break;
        }
        bytes.remove_prefix(static_cast<std::size_t>(count));
      }
      if (ok)
        ok = ::fsync(fd) == 0;
      if (::close(fd) != 0)
        ok = false;
#endif
      if (!ok)
      {
        std::error_code ignored;
        fs::remove(path, ignored);
      }
      return ok;
    }
    bool replace(const fs::path &from, const fs::path &to, std::string &error)
    {
#ifdef _WIN32
      if (MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
      error = "transaction replacement failed: Windows error " + std::to_string(GetLastError());
#else
      std::error_code ec;
      fs::rename(from, to, ec);
      if (!ec)
        return true;
      error = "transaction replacement failed: " + ec.message();
#endif
      return false;
    }
    bool write_state(const fs::path &path, const std::string &bytes, std::string &error)
    {
      const fs::path temporary = path.string() + "." + token();
      if (!write_new(temporary, bytes))
      {
        error = "cannot stage transaction recovery state";
        return false;
      }
      if (fs::exists(path))
        fs::permissions(temporary, fs::status(path).permissions());
      const bool ok = replace(temporary, path, error);
      if (!ok)
      {
        std::error_code ignored;
        fs::remove(temporary, ignored);
      }
      return ok;
    }
    struct RecoveryItem
    {
      fs::path target;
      std::optional<std::string> original, candidate;
      fs::perms permissions{fs::perms::unknown};
    };
    bool recover_transactions(const fs::path &root, std::string &error)
    {
      const auto base = root / ".vix" / "transactions";
      if (!safe_path(root, base))
      {
        error = "unsafe transaction directory";
        return false;
      }
      if (!fs::exists(base))
        return true;
      for (const auto &dir : fs::directory_iterator(base))
      {
        const auto journal = dir.path();
        if (!safe_path(root, journal) || !dir.is_directory())
        {
          error = "unsafe transaction journal";
          return false;
        }
        for (const auto &entry : fs::directory_iterator(journal))
          if (!safe_path(root, entry.path()) || !entry.is_regular_file())
          {
            error = "unsafe transaction evidence";
            return false;
          }
        const auto state = read_bytes(journal / "state");
        if (!state)
        {
          error = "unfinished transaction journal; original state preserved: " + journal.string();
          return false;
        }
        if (*state == "committed\n")
        {
          fs::remove_all(journal);
          continue;
        }
        if (*state != "prepared\n" && *state != "publishing\n")
        {
          error = "invalid transaction state";
          return false;
        }
        const auto meta = read_bytes(journal / "meta");
        if (!meta)
        {
          error = "missing transaction metadata";
          return false;
        }
        std::istringstream in(*meta);
        char kind;
        int existed;
        unsigned index;
        std::string relative;
        std::vector<RecoveryItem> items;
        while (in >> std::ws && !in.eof())
        {
          if (!(in >> kind >> existed >> index >> std::quoted(relative)))
          {
            error = "incomplete transaction metadata record";
            return false;
          }
          // Each record must end before the next begins.
          std::string remainder;
          std::getline(in, remainder);
          if (remainder.find_first_not_of(" \t\r") != std::string::npos)
          {
            error = "invalid transaction metadata suffix";
            return false;
          }
          const fs::path target = root / fs::path(relative);
          if ((kind != 'D' && kind != 'W') || (existed != 0 && existed != 1) ||
              index != items.size() || !safe_path(root, target) ||
              (!fs::path(relative).empty() && *fs::path(relative).begin() == ".vix") ||
              items.size() >= 1024)
          {
            error = "invalid transaction recovery path or record";
            return false;
          }
          RecoveryItem item{target, {}, {}};
          if (existed)
          {
            const auto originalPath = journal / ("original-" + std::to_string(index));
            item.original = read_bytes(originalPath);
            item.permissions = fs::status(originalPath).permissions();
          }
          if (kind == 'W')
            item.candidate = read_bytes(journal / ("candidate-" + std::to_string(index)));
          if ((existed && !item.original) || (kind == 'W' && !item.candidate))
          {
            error = "incomplete transaction evidence";
            return false;
          }
          const auto current = read_bytes(target);
          if (current != item.original && current != item.candidate)
          {
            error = "transaction recovery conflicts with external edits: " + target.string();
            return false;
          }
          items.push_back(std::move(item));
        }
        if (!in.eof() || items.empty())
        {
          error = "invalid transaction metadata";
          return false;
        }
        // Validate every record before changing any target.
        for (const auto &item : items)
        {
          if (read_bytes(item.target) == item.original)
            continue;
          if (item.original)
          {
            if (!write_state(item.target, *item.original, error))
              return false;
            fs::permissions(item.target, item.permissions);
          }
          else
            fs::remove(item.target);
        }
        fs::remove_all(journal);
      }
      return true;
    }
  } // namespace
  ProjectMutationLock::ProjectMutationLock(const fs::path &input)
  {
    try
    {
      const auto root = fs::absolute(input).lexically_normal();
      if (!fs::is_directory(root) || !safe_path(root, root / ".vix" / "locks"))
      {
        error_ = "unsafe or missing project root";
        return;
      }
      fs::create_directories(root / ".vix" / "locks");
      const auto path = root / ".vix" / "locks" / "project-mutation.lock";
      if (!safe_path(root, path) || (fs::exists(path) && fs::hard_link_count(path) != 1))
      {
        error_ = "unsafe project lock";
        return;
      }
#ifdef _WIN32
      const HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                        OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
      if (handle == INVALID_HANDLE_VALUE)
      {
        error_ = "another project mutation is active or lock access failed";
        return;
      }
      fd_ = reinterpret_cast<std::intptr_t>(handle);
#else
      fd_ = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
      if (fd_ < 0)
      {
        error_ = "cannot open project lock";
        return;
      }
      if (::flock(static_cast<int>(fd_), LOCK_EX | LOCK_NB) != 0)
      {
        ::close(static_cast<int>(fd_));
        fd_ = -1;
        error_ = "another project mutation is active";
        return;
      }
#endif
      if (!recover_transactions(root, error_))
        return;
    }
    catch (const std::exception &exception)
    {
      error_ = exception.what();
    }
  }
  ProjectMutationLock::~ProjectMutationLock()
  {
    if (fd_ == -1)
      return;
#ifdef _WIN32
    CloseHandle(reinterpret_cast<HANDLE>(fd_));
#else
    ::flock(static_cast<int>(fd_), LOCK_UN);
    ::close(static_cast<int>(fd_));
#endif
  }
  ProjectMutationTransaction::ProjectMutationTransaction(const fs::path &root)
      : root_(fs::absolute(root).lexically_normal())
  {
  }
  ProjectMutationTransaction::~ProjectMutationTransaction() { if (!finished_) rollback(); }
  bool ProjectMutationTransaction::stage_write(const fs::path &path, const std::string &bytes, std::string &error)
  {
    try
    {
      if (finished_ || !safe_path(root_, path) || bytes.size() > limit || items_.size() >= 1024)
      {
        error = "unsafe transaction write";
        return false;
      }
      Item item;
      item.path = path;
      item.original = read_bytes(path);
      if (item.original)
        item.permissions = fs::status(path).permissions();
      item.candidate = bytes;
      item.temporary = path.string() + ".vix-txn-" + token();
      if (!write_new(item.temporary, bytes))
      {
        error = "cannot stage exclusive transaction file";
        return false;
      }
      if (item.original)
      {
        std::error_code ec;
        fs::permissions(item.temporary, fs::status(path).permissions(), ec);
        if (ec)
        {
          fs::remove(item.temporary);
          error = "cannot preserve staged file permissions";
          return false;
        }
      }
      items_.push_back(std::move(item));
      return true;
    }
    catch (const std::exception &exception)
    {
      error = exception.what();
      return false;
    }
  }
  bool ProjectMutationTransaction::stage_delete(const fs::path &path, std::string &error)
  {
    try
    {
      if (finished_ || !safe_path(root_, path))
      {
        error = "unsafe transaction deletion";
        return false;
      }
      Item item;
      item.path = path;
      item.original = read_bytes(path);
      if (item.original)
        item.permissions = fs::status(path).permissions();
      item.deletion = true;
      items_.push_back(std::move(item));
      return true;
    }
    catch (const std::exception &exception)
    {
      error = exception.what();
      return false;
    }
  }
  bool ProjectMutationTransaction::prepare_journal(std::string &error)
  {
    const auto base = root_ / ".vix" / "transactions";
    if (!safe_path(root_, base))
    {
      error = "unsafe transaction directory";
      return false;
    }
    fs::create_directories(base);
    journal_ = base / ("txn-" + token());
    if (!fs::create_directory(journal_))
    {
      error = "transaction journal already exists";
      journal_.clear();
      return false;
    }
    std::ostringstream meta;
    for (std::size_t i = 0; i < items_.size(); ++i)
    {
      auto &item = items_[i];
      meta << (item.deletion ? 'D' : 'W') << ' ' << (item.original ? 1 : 0) << ' ' << i << ' '
           << std::quoted(item.path.lexically_relative(root_).generic_string()) << '\n';
      if (item.original && !write_new(journal_ / ("original-" + std::to_string(i)), *item.original))
        return false;
      if (item.original)
        fs::permissions(journal_ / ("original-" + std::to_string(i)), item.permissions);
      if (item.candidate &&
          !write_new(journal_ / ("candidate-" + std::to_string(i)), *item.candidate))
        return false;
      if (!item.temporary.empty())
      {
        const auto staged = journal_ / ("staged-" + std::to_string(i));
        fs::rename(item.temporary, staged);
        item.temporary = staged;
      }
    }
    if (!write_new(journal_ / "meta", meta.str()) || !write_new(journal_ / "state", "prepared\n"))
    {
      error = "cannot prepare transaction evidence";
      return false;
    }
    journalPrepared_ = true;
    return true;
  }
  void ProjectMutationTransaction::cleanup_journal()
  {
    if (!journal_.empty())
    {
      std::error_code ignored;
      fs::remove_all(journal_, ignored);
    }
  }
  bool ProjectMutationTransaction::commit(std::string &error)
  {
    try
    {
      if (finished_)
      {
        error = "transaction already finished";
        return false;
      }
      if (items_.empty())
      {
        finished_ = true;
        return true;
      }
      for (const auto &item : items_)
        if (!safe_path(root_, item.path) || read_bytes(item.path) != item.original)
        {
          error = "project state changed before publication";
          return false;
        }
      if (!prepare_journal(error) || !write_state(journal_ / "state", "publishing\n", error))
      {
        rollback();
        return false;
      }
      for (std::size_t i = 0; i < items_.size(); ++i)
      {
        auto &item = items_[i];
        if (failPublishAt_ && i == *failPublishAt_)
        {
          error = "commit failed (injected)";
          rollback();
          return false;
        }
        if (abandonPublishAt_ && i == *abandonPublishAt_)
        {
          error = "commit interrupted (injected)";
          finished_ = true;
          return false;
        }
        if (item.deletion)
          fs::remove(item.path);
        else if (!replace(item.temporary, item.path, error))
        {
          rollback();
          return false;
        }
        item.published = true;
      }
      if (!write_state(journal_ / "state", "committed\n", error))
      {
        finished_ = true;
        error = "publication completed but journal completion failed; recovery evidence retained";
        return false;
      }
      finished_ = true;
      cleanup_journal();
      return true;
    }
    catch (const std::exception &exception)
    {
      error = exception.what();
      rollback();
      return false;
    }
  }
  void ProjectMutationTransaction::rollback()
  {
    bool restored = true;
    for (auto it = items_.rbegin(); it != items_.rend(); ++it)
    {
      try
      {
        if (it->published)
        {
          if (!safe_path(root_, it->path) || read_bytes(it->path) != it->candidate)
          {
            restored = false;
            continue;
          }
          std::string error;
          if (it->original)
          {
            if (!write_state(it->path, *it->original, error))
              restored = false;
            else
              fs::permissions(it->path, it->permissions);
          }
          else
            fs::remove(it->path);
        }
        if (!it->temporary.empty())
          fs::remove(it->temporary);
      }
      catch (...)
      {
        restored = false;
      }
    }
    finished_ = true;
    if (restored)
      cleanup_journal();
  }
}
