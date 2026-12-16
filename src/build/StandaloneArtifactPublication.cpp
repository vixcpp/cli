#include <vix/cli/build/StandaloneArtifactPublication.hpp>

#include <vix/cli/util/Hash.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#if defined(__linux__)
#include <linux/fs.h>
#include <sys/syscall.h>
#endif

namespace vix::cli::build
{
  namespace fs = std::filesystem;
  namespace
  {
    constexpr std::uint64_t fnvOffset = 1469598103934665603ull;
    std::atomic<unsigned long long> temporaryCounter{0};

    struct DirectoryLock
    {
#ifdef _WIN32
      HANDLE handle = nullptr;
      explicit DirectoryLock(const fs::path &directory)
      {
        const auto key = util::hex64(util::fnv1a64_str(
            directory.string(), fnvOffset));
        const std::wstring name = L"Local\\VixStandaloneOutput-" +
                                  std::wstring(key.begin(), key.end());
        handle = CreateMutexW(nullptr, FALSE, name.c_str());
        const DWORD acquired = handle ? WaitForSingleObject(handle, INFINITE)
                                      : WAIT_FAILED;
        if (handle && acquired != WAIT_OBJECT_0 && acquired != WAIT_ABANDONED)
        {
          CloseHandle(handle);
          handle = nullptr;
        }
      }
      ~DirectoryLock()
      {
        if (handle) { ReleaseMutex(handle); CloseHandle(handle); }
      }
      bool valid() const { return handle != nullptr; }
#else
      int descriptor = -1;
      explicit DirectoryLock(const fs::path &directory)
      {
        descriptor = ::open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (descriptor >= 0 && ::flock(descriptor, LOCK_EX) != 0)
        {
          ::close(descriptor);
          descriptor = -1;
        }
      }
      ~DirectoryLock()
      {
        if (descriptor >= 0) { ::flock(descriptor, LOCK_UN); ::close(descriptor); }
      }
      bool valid() const { return descriptor >= 0; }
#endif
    };

    struct TemporaryFiles
    {
      std::vector<fs::path> paths;
      ~TemporaryFiles()
      {
        for (const auto &path : paths)
        {
          std::error_code ignored;
          fs::remove(path, ignored);
        }
      }
    };

    fs::path temporary_path(const fs::path &directory)
    {
      const auto tick = std::chrono::steady_clock::now()
                            .time_since_epoch().count();
      const auto sequence = temporaryCounter.fetch_add(1);
      return directory / (".vix-output-tmp-" + std::to_string(tick) +
                          "-" + std::to_string(sequence));
    }

    fs::file_status status_without_following(const fs::path &path,
                                             std::error_code &error)
    {
      auto status = fs::symlink_status(path, error);
      if (error == std::errc::no_such_file_or_directory)
      {
        error.clear();
        return fs::file_status{fs::file_type::not_found};
      }
      return status;
    }

    bool atomic_replace(const fs::path &from, const fs::path &to,
                        std::error_code &error)
    {
#ifdef _WIN32
      if (MoveFileExW(from.c_str(), to.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
      error = std::error_code(static_cast<int>(GetLastError()),
                              std::system_category());
      return false;
#else
      fs::rename(from, to, error);
      return !error;
#endif
    }

    bool install_without_replace(const fs::path &from, const fs::path &to,
                                 std::error_code &error)
    {
      fs::create_hard_link(from, to, error);
      if (error) return false;
      std::error_code ignored;
      fs::remove(from, ignored);
      return true;
    }

    bool write_receipt(const fs::path &path, const fs::path &source,
                       const fs::path &destination,
                       const std::set<std::string> &digests, bool exists,
                       TemporaryFiles &temporary, std::string &diagnostic)
    {
      nlohmann::json document{{"format", 1},
                              {"source", source.string()},
                              {"destination", destination.string()},
                              {"sha256", digests}};
      const fs::path pending = temporary_path(path.parent_path());
      temporary.paths.push_back(pending);
      {
        std::ofstream output(pending, std::ios::binary | std::ios::trunc);
        output << document.dump() << '\n';
        output.flush();
        if (!output)
        {
          diagnostic = "cannot write standalone output ownership receipt";
          return false;
        }
      }
      std::error_code ec;
      fs::permissions(pending, fs::perms::owner_read | fs::perms::owner_write,
                      fs::perm_options::replace, ec);
      if (ec)
      {
        diagnostic = "cannot protect standalone output ownership receipt: " +
                     ec.message();
        return false;
      }
      if (exists ? !atomic_replace(pending, path, ec)
                 : !install_without_replace(pending, path, ec))
      {
        diagnostic = "cannot publish standalone output ownership receipt: " +
                     ec.message();
        return false;
      }
      return true;
    }

    bool read_receipt(const fs::path &path, const fs::path &source,
                      const fs::path &destination,
                      std::set<std::string> &digests)
    {
      try
      {
        std::error_code sizeError;
        if (fs::file_size(path, sizeError) > 8192 || sizeError)
          return false;
        std::ifstream input(path, std::ios::binary);
        if (!input) return false;
        const auto document = nlohmann::json::parse(input);
        if (document.at("format").get<int>() != 1 ||
            document.at("source").get<std::string>() != source.string() ||
            document.at("destination").get<std::string>() != destination.string())
          return false;
        const auto listed = document.at("sha256").get<std::set<std::string>>();
        if (listed.empty()) return false;
        for (const auto &digest : listed)
          if (digest.size() != 64 ||
              !std::all_of(digest.begin(), digest.end(), [](char ch) {
                return (ch >= '0' && ch <= '9') ||
                       (ch >= 'a' && ch <= 'f');
              }))
            return false;
        digests = listed;
        return true;
      }
      catch (const std::exception &)
      {
        return false;
      }
    }

    bool executable_permissions(const fs::path &path)
    {
      std::error_code ec;
      const auto permissions = fs::status(path, ec).permissions();
      if (ec) return false;
      const auto executable = fs::perms::owner_exec | fs::perms::group_exec |
                              fs::perms::others_exec;
      return (permissions & executable) != fs::perms::none;
    }

    bool ensure_runtime_directory(const fs::path &path, bool &created,
                                  std::string &diagnostic)
    {
      std::error_code ec;
      const auto before = status_without_following(path, ec);
      if (ec || (fs::exists(before) && !fs::is_directory(before)))
      {
        diagnostic = "standalone runtime directory is obstructed: " + path.string();
        return false;
      }
      created = !fs::exists(before);
      if (created && !fs::create_directory(path, ec))
      {
        diagnostic = "cannot create standalone runtime directory: " + path.string();
        return false;
      }
      const auto after = status_without_following(path, ec);
      if (ec || !fs::is_directory(after))
      {
        diagnostic = "standalone runtime directory changed: " + path.string();
        return false;
      }
      return true;
    }

    bool publish_runtime_bundle(const fs::path &parent,
                                const SdkRuntimeBundle &bundle,
                                std::string &diagnostic)
    {
      if (bundle.sdkFingerprint.size() != 64 ||
          !std::all_of(bundle.sdkFingerprint.begin(), bundle.sdkFingerprint.end(),
                       [](char ch) { return (ch >= '0' && ch <= '9') ||
                                            (ch >= 'a' && ch <= 'f'); }))
      {
        diagnostic = "standalone runtime SDK fingerprint is invalid";
        return false;
      }
      std::map<std::string, std::string> digests;
      for (const auto &[name, source] : bundle.libraries)
      {
        if (name.empty() || name == "." || name == ".." ||
            fs::path(name).filename() != name ||
            name.find(':') != std::string::npos ||
            name.find('\\') != std::string::npos)
        {
          diagnostic = "standalone runtime library name is invalid";
          return false;
        }
        const auto digest = util::sha256_file(source);
        if (!digest)
        {
          diagnostic = "SDK-managed runtime library is unavailable: " + source.string();
          return false;
        }
        const auto expected = bundle.expectedDigests.find(name);
        if (expected == bundle.expectedDigests.end() || expected->second != *digest)
        {
          diagnostic = "SDK-managed runtime library no longer matches verified SDK metadata: " +
                       source.string();
          return false;
        }
        digests.emplace(name, *digest);
      }
      if (digests.empty()) return true;
      bool createdTop = false;
      const fs::path top = parent / ".vix-runtime";
      if (!ensure_runtime_directory(top, createdTop, diagnostic)) return false;
      bool createdBundle = false;
      const fs::path directory = top / bundle.sdkFingerprint;
      if (!ensure_runtime_directory(directory, createdBundle, diagnostic)) return false;
      const fs::path receipt = directory / ".vix-runtime-receipt.json";
      std::error_code ec;
      const auto receiptStatus = status_without_following(receipt, ec);
      if (ec || (fs::exists(receiptStatus) && !fs::is_regular_file(receiptStatus)))
      {
        diagnostic = "standalone runtime receipt is obstructed";
        return false;
      }
      const bool receiptExists = fs::exists(receiptStatus);
      const nlohmann::json expected{{"format", 1},
                                    {"sdk_fingerprint", bundle.sdkFingerprint},
                                    {"libraries", digests}};
      if (receiptExists)
      {
        try
        {
          if (fs::file_size(receipt) > 8192)
            throw std::runtime_error("oversized receipt");
          std::ifstream input(receipt, std::ios::binary);
          if (!input || nlohmann::json::parse(input) != expected)
            throw std::runtime_error("receipt mismatch");
        }
        catch (const std::exception &)
        {
          diagnostic = "standalone runtime bundle has an invalid ownership receipt";
          return false;
        }
      }
      else
      {
        if (!createdBundle)
        {
          diagnostic = "standalone runtime bundle already exists without a Vix receipt";
          return false;
        }
        TemporaryFiles temporary;
        const fs::path pending = temporary_path(directory);
        temporary.paths.push_back(pending);
        {
          std::ofstream output(pending, std::ios::binary);
          output << expected.dump() << '\n';
          output.flush();
          if (!output)
          {
            diagnostic = "cannot write standalone runtime ownership receipt";
            return false;
          }
        }
        fs::permissions(pending, fs::perms::owner_read | fs::perms::owner_write,
                        fs::perm_options::replace, ec);
        if (ec || !install_without_replace(pending, receipt, ec))
        {
          diagnostic = "cannot publish standalone runtime ownership receipt";
          return false;
        }
      }
      for (const auto &[name, source] : bundle.libraries)
      {
        const fs::path target = directory / name;
        ec.clear();
        const auto status = status_without_following(target, ec);
        if (ec || (fs::exists(status) && !fs::is_regular_file(status)))
        {
          diagnostic = "standalone runtime library destination is obstructed: " +
                       target.string();
          return false;
        }
        if (fs::exists(status))
        {
          if (util::sha256_file(target) != std::optional<std::string>{digests.at(name)})
          {
            diagnostic = "standalone runtime library changed outside Vix: " +
                         target.string();
            return false;
          }
          continue;
        }
        TemporaryFiles temporary;
        const fs::path pending = temporary_path(directory);
        temporary.paths.push_back(pending);
        const bool copied = fs::copy_file(source, pending,
                                          fs::copy_options::none, ec);
        if (!ec && copied)
        {
          const auto permissions = fs::status(source, ec).permissions();
          if (!ec)
            fs::permissions(pending, permissions, fs::perm_options::replace, ec);
        }
        if (ec || !copied ||
            util::sha256_file(pending) != std::optional<std::string>{digests.at(name)})
        {
          diagnostic = "cannot stage SDK-managed runtime library: " + name;
          return false;
        }
        if (!install_without_replace(pending, target, ec))
        {
          diagnostic = "cannot publish SDK-managed runtime library: " + name;
          return false;
        }
      }
      (void)createdTop;
      return true;
    }

    bool exchange_existing(const fs::path &pending, const fs::path &destination,
                           const std::string &expectedOld,
                           std::string &diagnostic,
                           bool &preservePending)
    {
#if defined(__linux__)
      if (::syscall(SYS_renameat2, AT_FDCWD, pending.c_str(), AT_FDCWD,
                    destination.c_str(), RENAME_EXCHANGE) != 0)
      {
        diagnostic = "cannot atomically replace standalone output: " +
                     std::error_code(errno, std::generic_category()).message();
        return false;
      }
      std::error_code ec;
      const auto displaced = status_without_following(pending, ec);
      const auto observed = ec || !fs::is_regular_file(displaced)
                                ? std::optional<std::string>{}
                                : util::sha256_file(pending);
      if (!observed || *observed != expectedOld)
      {
        if (::syscall(SYS_renameat2, AT_FDCWD, pending.c_str(), AT_FDCWD,
                      destination.c_str(), RENAME_EXCHANGE) != 0)
        {
          preservePending = true;
          diagnostic = "standalone output changed concurrently; prior file is retained at " +
                       pending.string();
        }
        else
          diagnostic = "standalone output changed during publication";
        return false;
      }
      return true;
#else
      std::error_code ec;
      if (!atomic_replace(pending, destination, ec))
      {
        diagnostic = "cannot atomically replace standalone output: " + ec.message();
        return false;
      }
      (void)expectedOld;
      (void)preservePending;
      return true;
#endif
    }
  }

  StandalonePublication publish_standalone_artifact(
      const fs::path &cachedBinary, const fs::path &source,
      const fs::path &destination,
      const SdkRuntimeBundle *runtime)
  {
    StandalonePublication result;
    std::error_code ec;
    const fs::path requested = fs::absolute(destination, ec).lexically_normal();
    if (ec || requested.filename().empty())
    {
      result.diagnostic = "standalone output path is invalid";
      return result;
    }
    result.output = requested;
    const fs::path parent = fs::canonical(requested.parent_path(), ec);
    if (ec || !fs::is_directory(parent, ec) || ec)
    {
      result.diagnostic = "standalone output directory must already exist: " +
                          requested.parent_path().string();
      return result;
    }
    const fs::path final = parent / requested.filename();
    const fs::path input = fs::canonical(source, ec);
    if (ec)
    {
      result.diagnostic = "standalone source is unavailable";
      return result;
    }
    const fs::path cached = fs::canonical(cachedBinary, ec);
    if (ec || !fs::is_regular_file(cached))
    {
      result.diagnostic = "built standalone executable is unavailable";
      return result;
    }
    if (final == input || final == cached)
    {
      result.diagnostic = "standalone output collides with its source or build artifact";
      return result;
    }
    const auto digest = util::sha256_file(cached);
    if (!digest || !executable_permissions(cached))
    {
      result.diagnostic = "built standalone artifact is not a readable executable";
      return result;
    }
    DirectoryLock lock(parent);
    if (!lock.valid())
    {
      result.diagnostic = "cannot lock standalone output directory";
      return result;
    }

    const auto finalStatus = status_without_following(final, ec);
    if (ec || (fs::exists(finalStatus) && !fs::is_regular_file(finalStatus)))
    {
      result.diagnostic = "standalone output is a directory, symlink or non-regular file: " +
                          requested.string();
      return result;
    }
    const bool exists = fs::exists(finalStatus);
    if (exists && (fs::equivalent(final, input, ec) ||
                   fs::equivalent(final, cached, ec)))
    {
      result.diagnostic = "standalone output collides with its source or build artifact";
      return result;
    }
    const auto key = util::hex64(util::fnv1a64_str(final.string(), fnvOffset));
    const fs::path receipt = parent / (".vix-output-" + key + ".json");
    ec.clear();
    const auto receiptStatus = status_without_following(receipt, ec);
    if (ec || (fs::exists(receiptStatus) && !fs::is_regular_file(receiptStatus)))
    {
      result.diagnostic = "standalone output ownership receipt is obstructed";
      return result;
    }
    const bool receiptExists = fs::exists(receiptStatus);
    std::set<std::string> allowed;
    if (receiptExists && !read_receipt(receipt, input, final, allowed))
    {
      result.diagnostic = "standalone output has an invalid or unrelated ownership receipt";
      return result;
    }
    if (exists && !receiptExists)
    {
      result.diagnostic = "standalone output already exists and is not a verified Vix artifact: " +
                          requested.string();
      return result;
    }
    std::string oldDigest;
    if (exists)
    {
      const auto observed = util::sha256_file(final);
      if (!observed || !allowed.contains(*observed))
      {
        result.diagnostic = "standalone output changed outside Vix: " +
                            requested.string();
        return result;
      }
      oldDigest = *observed;
    }

    if (runtime && !publish_runtime_bundle(parent, *runtime, result.diagnostic))
      return result;
    if (exists && oldDigest == *digest && executable_permissions(final))
    {
      result.succeeded = true;
      result.unchanged = true;
      return result;
    }

    TemporaryFiles temporary;
    const fs::path pending = temporary_path(parent);
    temporary.paths.push_back(pending);
    const bool copied = fs::copy_file(cached, pending,
                                      fs::copy_options::none, ec);
    if (ec || !copied)
    {
      result.diagnostic = "cannot prepare standalone output: " +
                          (ec ? ec.message() : "temporary path already exists");
      return result;
    }
    const auto permissions = fs::status(cached, ec).permissions();
    if (!ec)
      fs::permissions(pending, permissions, fs::perm_options::replace, ec);
    if (ec)
    {
      result.diagnostic = "cannot preserve standalone executable permissions";
      return result;
    }
    if (util::sha256_file(pending) != digest)
    {
      result.diagnostic = "standalone output copy failed integrity verification";
      return result;
    }
    std::set<std::string> transitional{*digest};
    if (exists) transitional.insert(oldDigest);
    if (!write_receipt(receipt, input, final, transitional, receiptExists,
                       temporary, result.diagnostic))
      return result;

    if (exists)
    {
      bool preservePending = false;
      if (!exchange_existing(pending, final, oldDigest, result.diagnostic,
                             preservePending))
      {
        if (preservePending)
          temporary.paths.erase(
              std::remove(temporary.paths.begin(), temporary.paths.end(), pending),
              temporary.paths.end());
        return result;
      }
    }
    else if (!install_without_replace(pending, final, ec))
    {
      result.diagnostic = "standalone output appeared during publication: " +
                          ec.message();
      return result;
    }
    // The transitional receipt accepts either the old or new content after
    // interruption. Narrowing it is best effort once the output is installed.
    std::string ignored;
    (void)write_receipt(receipt, input, final, {*digest}, true,
                        temporary, ignored);
    result.succeeded = true;
    return result;
  }

  bool publish_sdk_runtime_bundle(const fs::path &artifactDirectory,
                                  const SdkRuntimeBundle &runtime,
                                  std::string &diagnostic)
  {
    std::error_code ec;
    const fs::path directory = fs::canonical(artifactDirectory, ec);
    if (ec || !fs::is_directory(directory, ec) || ec)
    {
      diagnostic = "native artifact directory is unavailable for SDK runtime publication";
      return false;
    }
    DirectoryLock lock(directory);
    if (!lock.valid())
    {
      diagnostic = "cannot lock native artifact directory for SDK runtime publication";
      return false;
    }
    return publish_runtime_bundle(directory, runtime, diagnostic);
  }
}
