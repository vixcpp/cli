#include <vix/cli/distribution/Runtime.hpp>
#include "ArchiveInput.hpp"
#include "WindowsJunction.hpp"
#include "WindowsUserPath.hpp"
#include "DistributionTreePublication.hpp"
#include "InstallationIntent.hpp"
#include "InstallationOwnership.hpp"
#include "OwnedInstallationTree.hpp"
#include <vix/cli/util/NativePathText.hpp>
#include <vix/cli/util/Utf8.hpp>
#include <vix/env/GetNative.hpp>
#include <vix/engine/ObjectCache.hpp>

#include <vix/engine/detail/tomlplusplus/toml.hpp>
#include <vix/requests/Client.hpp>
#include <vix/requests/Url.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace vix::cli::distribution
{
  namespace
  {
    namespace fs = std::filesystem;

    Error fail(ErrorCode code, std::string message)
    {
      return {code, std::move(message)};
    }

    using detail::ordinary_directory;
    using detail::promote_release_tree;
    using RemoveTreeOnExit = detail::OwnedDistributionStage;

    class InstallationLock
    {
#ifdef _WIN32
      HANDLE handle_{INVALID_HANDLE_VALUE};
      OVERLAPPED overlap_{};
#else
      int fd_{-1};
#endif
    public:
      explicit InstallationLock(const fs::path &root, const fs::path &name = "upgrade.lock")
      {
        // Preserve the existing lock locator for cross-version serialization.
        const auto path = root / name;
        std::error_code ec;
        const auto status = fs::symlink_status(path, ec);
        if (!ec && fs::is_symlink(status))
          return;
        if (ec != std::errc::no_such_file_or_directory && ec)
          return;
#ifdef _WIN32
        handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        BY_HANDLE_FILE_INFORMATION information{};
        const bool safeHandle = handle_ != INVALID_HANDLE_VALUE &&
                                GetFileInformationByHandle(handle_, &information) &&
                                (information.dwFileAttributes &
                                 (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) == 0 &&
                                information.nNumberOfLinks == 1;
        if (handle_ != INVALID_HANDLE_VALUE &&
            (!safeHandle ||
             !LockFileEx(handle_, LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, MAXDWORD, &overlap_)))
        {
          CloseHandle(handle_);
          handle_ = INVALID_HANDLE_VALUE;
        }
#else
        fd_ = ::open(path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
        struct stat information
        {
        };
        const bool safeHandle = fd_ >= 0 && ::fstat(fd_, &information) == 0 &&
                                S_ISREG(information.st_mode) && information.st_nlink == 1 &&
                                information.st_uid == ::geteuid() &&
                                (information.st_mode & 0077) == 0;
        if (fd_ >= 0 && (!safeHandle || ::flock(fd_, LOCK_EX) != 0))
        {
          ::close(fd_);
          fd_ = -1;
        }
#endif
      }
      ~InstallationLock()
      {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE)
        {
          UnlockFileEx(handle_, 0, MAXDWORD, MAXDWORD, &overlap_);
          CloseHandle(handle_);
        }
#else
        if (fd_ >= 0)
        {
          ::flock(fd_, LOCK_UN);
          ::close(fd_);
        }
#endif
      }
      InstallationLock(const InstallationLock &) = delete;
      bool valid() const
      {
#ifdef _WIN32
        return handle_ != INVALID_HANDLE_VALUE;
#else
        return fd_ >= 0;
#endif
      }
    };

    Result<Unit> retire_installation_metadata(const fs::path &path)
    {
      std::error_code ec;
      const auto status = fs::symlink_status(path, ec);
      if (ec == std::errc::no_such_file_or_directory || status.type() == fs::file_type::not_found)
        return {Unit{}, {}};
#ifdef _WIN32
      const DWORD attributes = GetFileAttributesW(path.c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return {{},
                fail(ErrorCode::staging_failed,
                     "stale receipt staging file is unsafe or cannot be retired")};
#endif
      if (ec || !fs::is_regular_file(status) || fs::is_symlink(status) ||
          fs::hard_link_count(path, ec) != 1 || ec || !fs::remove(path, ec) || ec)
        return {{},
                fail(ErrorCode::staging_failed,
                     "stale receipt staging file is unsafe or cannot be retired")};
      return {Unit{}, {}};
    }

    Result<Unit> clear_interrupted_receipt_temp(const fs::path &root)
    { return retire_installation_metadata(root / "install.toml.next"); }

    Result<Unit> clear_interrupted_upgrade_staging(const fs::path &root)
    {
      const auto staging = root / "staging";
      std::error_code ec;
      const auto status = fs::symlink_status(staging, ec);
      if (ec == std::errc::no_such_file_or_directory || status.type() == fs::file_type::not_found)
        return {Unit{}, {}};
      if (ec || !fs::is_directory(status) || fs::is_symlink(status))
        return {
            {},
            fail(ErrorCode::staging_failed, "distribution staging root is invalid or symlinked")};
#ifdef _WIN32
      const DWORD attributes = GetFileAttributesW(staging.c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES ||
          (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
              FILE_ATTRIBUTE_DIRECTORY)
        return {
            {},
            fail(ErrorCode::staging_failed, "distribution staging root is invalid or symlinked")};
#endif
      fs::directory_iterator entry{staging, ec};
      const fs::directory_iterator end;
      while (!ec && entry != end)
      {
        const fs::path path = entry->path();
        entry.increment(ec);
        if (ec)
          return {{},
                  fail(ErrorCode::staging_failed, "interrupted staging data could not be retired")};
        const auto retired = detail::retire_owned_installation_tree(path);
        if (!retired.valid()) return retired;
      }
      if (ec)
        return {{}, fail(ErrorCode::staging_failed, "interrupted staging could not be inspected")};
      return {Unit{}, {}};
    }

    Result<Unit> publish_installation_metadata(const fs::path &receiptPath, std::string_view bytes)
    {
      auto temporary = receiptPath;
      temporary += ".next";
      bool written = true;
#ifdef _WIN32
      HANDLE output = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
      if (output == INVALID_HANDLE_VALUE)
        return {
            {},
            fail(ErrorCode::activation_failed, "installation metadata could not be staged")};
      std::size_t offset = 0;
      while (offset < bytes.size())
      {
        const DWORD amount = static_cast<DWORD>(std::min<std::size_t>(
            bytes.size() - offset, static_cast<std::size_t>(MAXDWORD)));
        DWORD count = 0;
        if (!WriteFile(output, bytes.data() + offset, amount, &count, nullptr) ||
            count == 0)
        {
          written = false;
          break;
        }
        offset += count;
      }
      written = written && FlushFileBuffers(output) != 0;
      written = CloseHandle(output) != 0 && written;
      if (!written)
      {
        DeleteFileW(temporary.c_str());
        return {{},
                fail(ErrorCode::activation_failed,
                     "installation metadata could not be written")};
      }
      if (!MoveFileExW(temporary.c_str(), receiptPath.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
      {
        DeleteFileW(temporary.c_str());
        return {{},
                fail(ErrorCode::activation_failed,
                     "installation metadata could not be replaced")};
      }
#else
      const int output =
          ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
      if (output < 0)
        return {
            {},
            fail(ErrorCode::activation_failed, "installation metadata could not be staged")};
      std::size_t offset = 0;
      while (offset < bytes.size())
      {
        const auto count =
            ::write(output, bytes.data() + offset, bytes.size() - offset);
        if (count < 0 && errno == EINTR)
          continue;
        if (count <= 0)
        {
          written = false;
          break;
        }
        offset += static_cast<std::size_t>(count);
      }
      written = written && ::fsync(output) == 0;
      written = (::close(output) == 0) && written;
      if (!written)
        ::unlink(temporary.c_str());
      std::error_code renameError;
      if (written)
        fs::rename(temporary, receiptPath, renameError);
      if (!written || renameError)
      {
        ::unlink(temporary.c_str());
        return {{},
                fail(ErrorCode::activation_failed,
                     "installation metadata could not be replaced")};
      }
#endif
      return {Unit{}, {}};
    }

    Result<Unit> publish_install_receipt(const fs::path &path, const InstallReceipt &receipt)
    {
      const auto bytes = serialize_install_receipt(receipt);
      if (!bytes.valid()) return {{}, bytes.error};
      return publish_installation_metadata(path, *bytes.value);
    }

    Result<std::string> read_install_receipt_bytes(const fs::path &path,
        std::uint64_t maximumBytes = maximum_install_receipt_bytes)
    {
      std::error_code ec;
      const auto status = fs::symlink_status(path, ec);
      if (ec || !fs::is_regular_file(status) || fs::is_symlink(status))
        return {{},
                fail(ErrorCode::invalid_receipt, "installation receipt is unavailable or unsafe")};
#ifdef _WIN32
      const DWORD attributes = GetFileAttributesW(path.c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return {{},
                fail(ErrorCode::invalid_receipt, "installation receipt is unavailable or unsafe")};
#endif
      const auto size = fs::file_size(path, ec);
      if (ec || size > maximumBytes)
        return {
            {},
            fail(ErrorCode::invalid_receipt, "installation receipt exceeds the supported size")};
      std::ifstream input(path, std::ios::binary);
      if (!input)
        return {{}, fail(ErrorCode::invalid_receipt, "installation receipt could not be opened")};
      std::string bytes(static_cast<std::size_t>(size), '\0');
      input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      if (static_cast<std::size_t>(input.gcount()) != bytes.size())
        return {{},
                fail(ErrorCode::invalid_receipt, "installation receipt changed while being read")};
      char extra{};
      if (input.get(extra))
        return {{},
                fail(ErrorCode::invalid_receipt, "installation receipt changed while being read")};
      if (!input.eof() && input.bad())
        return {{}, fail(ErrorCode::invalid_receipt, "installation receipt could not be read")};
      return {std::move(bytes), {}};
    }

    std::optional<fs::path> environment_path(const char *name)
    {
      const auto value = vix::env::get_native(name);
      if (!value)
      {
        if (value.error().code() == vix::error::ErrorCode::NotFound) return std::nullopt;
        throw std::runtime_error(std::string{"cannot read installation environment variable: "} + name);
      }
      if (value.value().empty()) return std::nullopt;
      return fs::path{value.value()};
    }

    bool https_url(const std::string &text)
    {
      try
      {
        return vix::requests::Url::parse(text).is_https();
      }
      catch (const std::exception &)
      {
        return false;
      }
    }

    std::optional<std::string> string_field(const toml::table &table, std::string_view name)
    {
      const auto *node = table.get(name);
      if (!node)
        return std::nullopt;
      const auto value = node->value<std::string>();
      return value ? std::optional<std::string>{*value} : std::nullopt;
    }

    Result<std::string> get_metadata(const std::string &url, ErrorCode code)
    {
      if (!https_url(url))
        return {{}, fail(code, "release metadata location must use HTTPS")};
      std::string current = url;
      for (std::size_t redirects = 0; redirects <= 5; ++redirects)
      {
        try
        {
          vix::requests::RequestOptions options;
          options.follow_redirects = false;
          options.max_redirects = 0;
          options.verify_tls = true;
          options.set_timeout(std::chrono::seconds(30));
          std::string body;
          int status = 0;
          bool exceeded = false;
          std::optional<std::string> redirect;
          options.response_head_sink = [&](int responseStatus, const vix::requests::Headers &headers)
          {
            status = responseStatus;
            if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
              redirect = headers.get("Location");
          };
          options.body_sink = [&](std::span<const std::byte> chunk)
          {
            if (status != 200)
              return;
            constexpr std::size_t maximumMetadataBytes = 4 * 1024 * 1024;
            if (body.size() > maximumMetadataBytes || chunk.size() > maximumMetadataBytes - body.size())
            {
              exceeded = true;
              throw std::runtime_error("release metadata exceeds the configured bound");
            }
            body.append(reinterpret_cast<const char *>(chunk.data()), chunk.size());
          };
          vix::requests::Client client;
          const auto response = client.get(current, std::move(options));
          status = response.status_code();
          if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
          {
            if (!redirect || redirects == 5)
              break;
            const auto target = vix::requests::resolve_url_reference(vix::requests::Url::parse(current), *redirect);
            if (!https_url(target))
              break;
            current = target;
            continue;
          }
          if (status != 200 || exceeded || !https_url(current))
            return {{}, fail(code, "release metadata request failed")};
          return {std::move(body), {}};
        }
        catch (const std::exception &)
        {
          break;
        }
      }
      return {{}, fail(code, "release metadata request failed or left HTTPS")};
    }

    Result<std::filesystem::path> path_error(ErrorCode code, std::string message)
    {
      return {{}, fail(code, std::move(message))};
    }

    bool valid_version_path_component(const std::string &value)
    {
      return !value.empty() && value != "." && value != ".." &&
             value.find('/') == std::string::npos && value.find('\\') == std::string::npos;
    }

    bool qualified_target_sdk(std::string_view target)
    {
      return target == "android-arm64-v8a-api21" || target == "android-x86_64-api21" ||
             target == "wasm32-wasip2";
    }

    std::string version_string(const vix::cli::project::native::Version &version)
    {
      std::string result = std::to_string(version.major) + "." + std::to_string(version.minor) + "." +
                           std::to_string(version.patch);
      if (version.prerelease)
        result += "-" + *version.prerelease;
      return result;
    }

    std::optional<vix::cli::project::native::Version> parse_path_version(const std::string &value)
    {
      if (!valid_version_path_component(value) ||
          !std::all_of(value.begin(), value.end(), [](unsigned char c)
                       { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                                (c >= 'a' && c <= 'z') || c == '.' || c == '-'; }))
        return std::nullopt;
      const std::string text = "format = 1\ngeneration = \"current\"\nversion = \"" + value +
                               "\"\nchannel = \"stable\"\nsequence = 0\n\n[[artifact]]\nid = \"x\"\nhost = \"x86_64-linux-gnu\"\nlocation = \"https://invalid\"\narchive = \"tar.gz\"\ndigest = \"sha256:0000000000000000000000000000000000000000000000000000000000000000\"\n";
      const auto manifest = parse_release_manifest(text);
      return manifest.valid() ? std::optional{manifest.value->version} : std::nullopt;
    }

    // Call only after signature/archive verification and successful promotion
    // (including byte-for-byte authenticated reuse), under InstallationLock.
    Result<Unit> publish_version_ownership(const fs::path &root, const std::string &version,
        const HostPlatform &host, const DistributionArtifactDigest &archive)
    {
      const auto observed = detail::observe_distribution_tree(root / "versions" / version);
      if (!observed.valid()) return {{}, observed.error};
      const detail::InstallationOwnership owned{util::native_path_text(root), version, host.canonical(),
          archive, observed.value->entries};
      const auto serialized = detail::serialize_installation_ownership(owned);
      if (!serialized.valid()) return {{}, serialized.error};
      const auto directory = root / "ownership";
      std::error_code error;
      const auto status = fs::symlink_status(directory, error);
      if (error && error != std::errc::no_such_file_or_directory)
        return {{}, fail(ErrorCode::invalid_receipt, "installation ownership directory could not be inspected")};
      if (!fs::exists(status))
      {
        error.clear();
        fs::create_directory(directory, error);
        if (error) return {{}, fail(ErrorCode::staging_failed, "installation ownership directory could not be created")};
      }
      if (!ordinary_directory(directory))
        return {{}, fail(ErrorCode::invalid_receipt, "installation ownership directory is aliased or invalid")};
      const auto path = directory / (version + ".toml");
      const auto previousStatus = fs::symlink_status(path, error);
      if (error && error != std::errc::no_such_file_or_directory)
        return {{}, fail(ErrorCode::invalid_receipt, "installation ownership metadata could not be inspected")};
      if (fs::exists(previousStatus))
      {
        const auto bytes = read_install_receipt_bytes(path, detail::maximum_installation_ownership_bytes);
        if (!bytes.valid()) return {{}, bytes.error};
        const auto previous = detail::parse_installation_ownership(*bytes.value);
        if (!previous.valid() || *previous.value != owned)
          return {{}, fail(ErrorCode::invalid_receipt, "existing installation ownership differs from the authenticated version")};
        return {Unit{}, {}};
      }
      const auto temporary = retire_installation_metadata(directory / (version + ".toml.next"));
      if (!temporary.valid()) return temporary;
      // Observations cannot certify content replaced while metadata was prepared.
      vix::engine::InputFingerprintSession fresh;
      if (!detail::distribution_tree_observations_match(*observed.value, fresh))
        return {{}, fail(ErrorCode::invalid_distribution, "installation content changed before ownership publication")};
      return publish_installation_metadata(path, *serialized.value);
    }

    Result<Unit> reject_pending_uninstallation(const fs::path &root)
    {
      std::error_code error;
      const auto status = fs::symlink_status(root / "uninstall.pending.toml", error);
      if ((error && error != std::errc::no_such_file_or_directory) || fs::exists(status))
        return {{}, fail(ErrorCode::invalid_receipt, "a managed uninstallation is pending; resume it before installing or changing this distribution")};
      return {Unit{}, {}};
    }

    Result<detail::InstallationOwnership> read_version_ownership(const fs::path &root,
        const std::string &version, const HostPlatform &host)
    {
      if (!ordinary_directory(root / "ownership"))
        return {{}, fail(ErrorCode::invalid_receipt, "managed version has no ordinary ownership directory; its files were preserved")};
      const auto bytes = read_install_receipt_bytes(root / "ownership" / (version + ".toml"),
          detail::maximum_installation_ownership_bytes);
      if (!bytes.valid()) return {{}, bytes.error};
      const auto owned = detail::parse_installation_ownership(*bytes.value);
      if (!owned.valid() || owned.value->root != util::native_path_text(root) ||
          owned.value->version != version || owned.value->host != host.canonical())
        return {{}, fail(ErrorCode::invalid_receipt, "managed version ownership is invalid or belongs to another installation")};
      return owned;
    }

    Result<Unit> retire_inventoried_version(const fs::path &path, const detail::InstallationOwnership &owned)
    {
      const auto observed = detail::observe_distribution_tree(path);
      if (!observed.valid()) return {{}, observed.error};
      for (const auto &[name, identity] : observed.value->entries)
      {
        const auto expected = owned.entries.find(name);
        if (expected == owned.entries.end() || expected->second != identity)
          return {{}, fail(ErrorCode::invalid_distribution, "managed removal found changed or unowned content; remaining files were preserved")};
      }
      // A durable removal intent permits a subset after interruption. Never
      // use remove_all: even a newly introduced unknown file must survive.
      std::map<fs::path, std::string> witnesses;
      for (const auto &[relative, identity] : observed.value->witnesses) witnesses.emplace(relative, identity);
      vix::engine::InputFingerprintSession fresh;
      for (auto entry = observed.value->entries.rbegin(); entry != observed.value->entries.rend(); ++entry)
      {
        const auto relative = util::native_path_from_text(entry->first);
        const auto file = path / relative;
        auto parent = file.parent_path();
        while (parent != path)
        {
          if (!ordinary_directory(parent))
            return {{}, fail(ErrorCode::invalid_distribution, "managed removal refuses an aliased parent; remaining files were preserved")};
          parent = parent.parent_path();
        }
        if (!ordinary_directory(path))
          return {{}, fail(ErrorCode::invalid_distribution, "managed removal root changed; remaining files were preserved")};
        if (entry->second == "directory")
        {
          if (!ordinary_directory(file))
            return {{}, fail(ErrorCode::invalid_distribution, "managed removal directory changed; remaining files were preserved")};
        }
        else
        {
          const auto identity = fresh.file_observation_identity(file, false);
          const auto expected = witnesses.find(relative);
          if (!identity || expected == witnesses.end() || *identity != expected->second)
            return {{}, fail(ErrorCode::invalid_distribution, "managed removal entry changed; remaining files were preserved")};
#ifdef _WIN32
          const auto retired = detail::retire_owned_installation_tree(file);
          if (!retired.valid()) return retired;
          continue;
#endif
        }
        std::error_code error;
        if (!fs::remove(file, error) || error)
          return {{}, fail(ErrorCode::staging_failed, "managed file could not be removed; close programs using it and resume uninstallation")};
      }
      std::error_code error;
      if (!fs::remove(path, error) || error)
        return {{}, fail(ErrorCode::staging_failed, "managed version directory is not empty or could not be removed; remaining content was preserved")};
      return {Unit{}, {}};
    }
  }

  Result<DistributionSourceConfig> parse_distribution_source_config(const std::string &text)
  {
    try
    {
      const auto root = toml::parse(text);
      for (const auto &entry : root)
        if (entry.first.str() != "format" && entry.first.str() != "channels")
          return {{}, fail(ErrorCode::release_source_missing, "distribution source config contains an unsupported field")};
      const auto format = root["format"].value<std::int64_t>();
      const auto *channels = root.get_as<toml::table>("channels");
      if (!format || *format != 1 || !channels || channels->empty())
        return {{}, fail(ErrorCode::release_source_missing, "distribution source config must be format 1 with at least one channel")};
      DistributionSourceConfig result;
      for (const auto &entry : *channels)
      {
        const auto name = entry.first.str();
        const auto *table = entry.second.as_table();
        if (name.empty() || !table || table->size() != 2)
          return {{}, fail(ErrorCode::release_source_missing, "distribution channel source is malformed")};
        const auto manifest = string_field(*table, "manifest");
        const auto signature = string_field(*table, "signature");
        if (!manifest || !signature || !https_url(*manifest) || !https_url(*signature))
          return {{}, fail(ErrorCode::release_source_missing, "manifest and signature locations must use HTTPS")};
        result.channels.emplace(name, ChannelSource{*manifest, *signature});
      }
      return {std::move(result), {}};
    }
    catch (const std::exception &e)
    {
      return {{}, fail(ErrorCode::release_source_missing, e.what())};
    }
  }

  Result<DistributionSourceConfig> load_distribution_source_config(const fs::path &path)
  {
    std::ifstream input(path, std::ios::binary);
    if (!input)
      return {{}, fail(ErrorCode::release_source_missing, "distribution source configuration is unavailable")};
    const std::string text{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    if (!input.good() && !input.eof())
      return {{}, fail(ErrorCode::release_source_missing, "distribution source configuration could not be read")};
    return parse_distribution_source_config(text);
  }

  Result<fs::path> distribution_source_config_path(const fs::path &versionRoot)
  {
    if (versionRoot.empty())
      return {{}, fail(ErrorCode::release_source_missing, "distribution version root is empty")};
    return {versionRoot / "share" / "vix" / "distribution" / "source.toml", {}};
  }

  Result<fs::path> default_managed_vix_home()
  try
  {
    if (const auto overrideRoot = environment_path("VIX_HOME"))
    {
      const fs::path path{*overrideRoot};
      if (!path.is_absolute())
        return {{}, fail(ErrorCode::invalid_value, "VIX_HOME must be an absolute path")};
      return {path, {}};
    }
#ifdef _WIN32
    if (const auto local = environment_path("LOCALAPPDATA"); local && local->is_absolute())
      return {*local / "Programs" / "Vix", {}};
    return {{}, fail(ErrorCode::invalid_value, "an absolute LOCALAPPDATA or VIX_HOME is required for managed installation")};
#else
    if (const auto xdg = environment_path("XDG_DATA_HOME"))
    {
      const fs::path path{*xdg};
      if (!path.is_absolute())
        return {{}, fail(ErrorCode::invalid_value, "XDG_DATA_HOME must be an absolute path")};
      return {path / "vix", {}};
    }
    if (const auto home = environment_path("HOME"))
    {
      const fs::path path{*home};
      if (!path.is_absolute())
        return {{}, fail(ErrorCode::invalid_value, "HOME must be an absolute path for managed installation")};
      return {path / ".local" / "share" / "vix", {}};
    }
    return {{}, fail(ErrorCode::invalid_value, "HOME or XDG_DATA_HOME is required for managed installation")};
#endif
  }
  catch (const std::exception &error)
  { return {{}, fail(ErrorCode::invalid_value, error.what())}; }

  Result<fs::path> default_vix_executable_path()
  try
  {
#ifdef _WIN32
    const auto root = default_managed_vix_home();
    if (!root.valid()) return root;
    return {*root.value / "bin" / "vix.exe", {}};
#else
    const auto home = environment_path("HOME");
    if (!home)
      return {{}, fail(ErrorCode::invalid_value, "HOME is required to expose vix on PATH")};
    const fs::path path{*home};
    if (!path.is_absolute())
      return {{}, fail(ErrorCode::invalid_value, "HOME must be an absolute path to expose vix on PATH")};
    return {path / ".local" / "bin" / "vix", {}};
#endif
  }
  catch (const std::exception &error)
  { return {{}, fail(ErrorCode::invalid_value, error.what())}; }

  Result<ManagedUninstallationOutcome> uninstall_managed_distribution(const fs::path &root,
      const fs::path &executable, const HostPlatform &host)
  try
  {
    const auto platform = parse_host_platform(host.canonical());
    const auto nativeHost = detect_host_platform();
    if (!root.is_absolute() || root != root.lexically_normal() || !executable.is_absolute() ||
        executable != executable.lexically_normal() || !platform.valid() || *platform.value != host ||
        !ordinary_directory(root) || !nativeHost.valid() || *nativeHost.value != host)
      return {{}, fail(ErrorCode::invalid_receipt, "managed removal requires a real installation root, exact host and absolute normalized executable path")};
    InstallationLock lock{root};
    if (!lock.valid()) return {{}, fail(ErrorCode::activation_failed, "managed installation lock is unavailable for removal")};
    const auto present = [](const fs::path &path) -> Result<bool> {
      std::error_code error;
      const auto status = fs::symlink_status(path, error);
      if (error && error != std::errc::no_such_file_or_directory)
        return {{}, fail(ErrorCode::invalid_receipt, "managed removal path could not be inspected")};
      return {fs::exists(status), {}};
    };
    const auto pendingPath = root / "uninstall.pending.toml";
    const auto pending = present(pendingPath);
    if (!pending.valid()) return {{}, pending.error};
    const bool resuming = *pending.value;
    detail::UninstallationIntent intent;
    ManagedUninstallationOutcome outcome;
    ManagedInstallationActivator activator{root};
    if (resuming)
    {
      const auto bytes = read_install_receipt_bytes(pendingPath, detail::maximum_uninstallation_intent_bytes);
      if (!bytes.valid()) return {{}, bytes.error};
      const auto parsed = detail::parse_uninstallation_intent(*bytes.value);
      if (!parsed.valid()) return {{}, parsed.error};
      intent = *parsed.value;
      if (intent.root != util::native_path_text(root) || intent.executable != util::native_path_text(executable))
        return {{}, fail(ErrorCode::invalid_receipt, "pending removal belongs to another installation or executable")};
    }
    else
    {
      const auto installing = present(root / "install.pending.toml");
      if (!installing.valid()) return {{}, installing.error};
      if (*installing.value)
        return {{}, fail(ErrorCode::invalid_receipt, "finish or recover the pending installation before removal")};
      const auto receiptPresent = present(root / "install.toml");
      if (!receiptPresent.valid()) return {{}, receiptPresent.error};
      if (!*receiptPresent.value)
      {
        const auto active = activator.current_version();
        if (!active.valid() || active.value->has_value())
          return {{}, fail(ErrorCode::invalid_receipt, "an active installation without a managed receipt cannot be removed")};
        outcome.alreadyAbsent = true;
        return {std::move(outcome), {}};
      }
      const auto bytes = read_install_receipt_bytes(root / "install.toml");
      if (!bytes.valid()) return {{}, bytes.error};
      intent = {util::native_path_text(root), util::native_path_text(executable), *bytes.value, {}};
    }
    const auto receipt = parse_install_receipt(intent.receipt);
    if (!receipt.valid() || receipt.value->installKind != InstallKind::managed || receipt.value->generation != "current" ||
        receipt.value->installationRoot != util::native_path_text(root) || receipt.value->host != host)
      return {{}, fail(ErrorCode::invalid_receipt, "this installation is not owned by the managed remover for the selected host")};
    const auto active = activator.current_version();
    if (!active.valid()) return {{}, active.error};
    if (!resuming && (!active.value->has_value() || **active.value != version_string(receipt.value->version)))
      return {{}, fail(ErrorCode::invalid_receipt, "active version and managed receipt do not agree; recover installation before removal")};
    if (!ordinary_directory(root / "versions"))
      return {{}, fail(ErrorCode::invalid_receipt, "managed versions directory is missing or aliased")};
    if (!resuming)
    {
      std::error_code error;
      std::size_t count = 0;
      for (fs::directory_iterator entry{root / "versions", error}, end; !error && entry != end; entry.increment(error))
      {
        if (++count > 1000) return {{}, fail(ErrorCode::invalid_receipt, "managed removal exceeds its version inventory budget")};
        const auto version = util::native_path_text(entry->path().filename());
        if (!parse_path_version(version)) { outcome.preservedVersions.push_back(version); continue; }
        const auto ownershipPresent = present(root / "ownership" / (version + ".toml"));
        if (!ownershipPresent.valid()) return {{}, ownershipPresent.error};
        if (!*ownershipPresent.value) { outcome.preservedVersions.push_back(version); continue; }
        const auto owned = read_version_ownership(root, version, host);
        if (!owned.valid()) return {{}, owned.error};
        const auto tree = detail::observe_distribution_tree(entry->path());
        if (!tree.valid()) return {{}, tree.error};
        if (tree.value->entries != owned.value->entries)
          return {{}, fail(ErrorCode::invalid_distribution, "managed version contains modified or unowned content; no removal was started")};
        intent.versions.push_back(version);
      }
      if (error) return {{}, fail(ErrorCode::invalid_receipt, "managed versions could not be inventoried")};
      if (std::find(intent.versions.begin(), intent.versions.end(), **active.value) == intent.versions.end())
        return {{}, fail(ErrorCode::invalid_receipt, "active managed version lacks a reliable ownership inventory; its content was preserved")};
      std::sort(intent.versions.begin(), intent.versions.end());
    }
    if (active.value->has_value() && std::find(intent.versions.begin(), intent.versions.end(), **active.value) == intent.versions.end())
      return {{}, fail(ErrorCode::invalid_receipt, "pending removal does not own the active version")};
    std::optional<InstallationLock> exposureLock;
#ifdef _WIN32
    if (executable != root / "bin/vix.exe")
      return {{}, fail(ErrorCode::executable_exposure_failed, "Windows managed removal does not own this executable directory")};
    const auto exposed = detail::read_junction(root / "bin");
    if (!exposed.valid()) return {{}, exposed.error};
    if (exposed.value->has_value() && (**exposed.value).lexically_normal() != (root / "current/bin").lexically_normal())
      return {{}, fail(ErrorCode::executable_exposure_failed, "managed removal refuses an unrelated Windows executable directory")};
    std::optional<detail::WindowsUserPathChange> pathChange;
    const auto pathIntent = present(root / "user-path.toml");
    if (!pathIntent.valid()) return {{}, pathIntent.error};
    if (*pathIntent.value)
    {
      const auto bytes = read_install_receipt_bytes(root / "user-path.toml", 1024u * 1024u);
      if (!bytes.valid()) return {{}, bytes.error};
      const auto change = detail::parse_windows_user_path_intent(*bytes.value);
      auto bin = root / "bin"; bin.make_preferred();
      if (!change.valid() || change.value->directory != bin.u16string())
        return {{}, fail(ErrorCode::invalid_receipt, "Windows user PATH removal does not own its recorded directory")};
      pathChange = *change.value;
    }
#else
    const auto exposureParent = present(executable.parent_path());
    if (!exposureParent.valid()) return {{}, exposureParent.error};
    if (*exposureParent.value)
    {
      if (!ordinary_directory(executable.parent_path()))
        return {{}, fail(ErrorCode::executable_exposure_failed, "managed executable parent is aliased or invalid")};
      exposureLock.emplace(executable.parent_path(), ".vix-executable.lock");
      if (!exposureLock->valid()) return {{}, fail(ErrorCode::executable_exposure_failed, "managed executable removal lock is unavailable")};
    }
    const auto exposed = present(executable);
    if (!exposed.valid()) return {{}, exposed.error};
    if (*exposed.value)
    {
      std::error_code error;
      if (!fs::is_symlink(fs::symlink_status(executable, error)) || error)
        return {{}, fail(ErrorCode::executable_exposure_failed, "managed removal refuses an unrelated executable")};
      const auto target = fs::read_symlink(executable, error);
      if (error || (executable.parent_path() / target).lexically_normal() != root / "current/bin/vix")
        return {{}, fail(ErrorCode::executable_exposure_failed, "managed removal refuses an unrelated PATH entry")};
    }
#endif
    if (!resuming)
    {
      const auto bytes = detail::serialize_uninstallation_intent(intent);
      if (!bytes.valid()) return {{}, bytes.error};
      const auto temporary = retire_installation_metadata(root / "uninstall.pending.toml.next");
      if (!temporary.valid()) return {{}, temporary.error};
      const auto published = publish_installation_metadata(pendingPath, *bytes.value);
      if (!published.valid()) return {{}, published.error};
    }
#ifdef _WIN32
    if (pathChange)
    {
      const auto removed = detail::remove_windows_user_path(*pathChange);
      if (!removed.valid()) return {{}, removed.error};
    }
    if (exposed.value->has_value())
    {
      const auto removed = detail::remove_junction(root / "bin", **exposed.value);
      if (!removed.valid()) return {{}, removed.error};
    }
#else
    if (*exposed.value)
    {
      std::error_code error;
      if (!fs::remove(executable, error) || error)
        return {{}, fail(ErrorCode::executable_exposure_failed, "managed executable exposure could not be removed")};
    }
    auto backup = executable; backup += ".before-vix-managed";
    const auto backupPresent = present(backup);
    if (!backupPresent.valid()) return {{}, backupPresent.error};
    if (*backupPresent.value) outcome.unmanagedRecoveryExecutable = backup;
#endif
    const auto deactivated = activator.rollback({});
    if (!deactivated.valid()) return {{}, deactivated.error};
    for (const auto &version : intent.versions)
    {
      if (!parse_path_version(version)) return {{}, fail(ErrorCode::invalid_receipt, "pending removal contains an unsupported version")};
      const auto path = root / "versions" / version;
      const auto remaining = present(path);
      if (!remaining.valid()) return {{}, remaining.error};
      if (*remaining.value)
      {
        const auto owned = read_version_ownership(root, version, host);
        if (!owned.valid()) return {{}, owned.error};
        const auto retired = retire_inventoried_version(path, *owned.value);
        if (!retired.valid()) return {{}, retired.error};
      }
      const auto retired = retire_installation_metadata(root / "ownership" / (version + ".toml"));
      if (!retired.valid()) return {{}, retired.error};
      outcome.removedVersions.push_back(version);
    }
    const auto receiptPresent = present(root / "install.toml");
    if (!receiptPresent.valid()) return {{}, receiptPresent.error};
    if (*receiptPresent.value)
    {
      const auto currentReceipt = read_install_receipt_bytes(root / "install.toml");
      if (!currentReceipt.valid() || *currentReceipt.value != intent.receipt)
        return {{}, fail(ErrorCode::invalid_receipt, "installation receipt changed during removal; remaining metadata was preserved")};
      const auto retired = retire_installation_metadata(root / "install.toml");
      if (!retired.valid()) return {{}, retired.error};
    }
#ifdef _WIN32
    const auto retiredPath = retire_installation_metadata(root / "user-path.toml");
    if (!retiredPath.valid()) return {{}, retiredPath.error};
#endif
    outcome.preservedVersions.clear();
    std::error_code remainingError;
    for (fs::directory_iterator entry{root / "versions", remainingError}, end; !remainingError && entry != end; entry.increment(remainingError))
    {
      if (outcome.preservedVersions.size() == 1000)
        return {{}, fail(ErrorCode::invalid_receipt, "remaining unmanaged versions exceed the reporting budget; metadata was preserved")};
      outcome.preservedVersions.push_back(util::native_path_text(entry->path().filename()));
    }
    if (remainingError) return {{}, fail(ErrorCode::invalid_receipt, "remaining versions could not be observed; removal intent was preserved")};
    const auto completed = retire_installation_metadata(pendingPath);
    if (!completed.valid()) return {{}, completed.error};
    return {std::move(outcome), {}};
  }
  catch (const fs::filesystem_error &)
  { return {{}, fail(ErrorCode::invalid_distribution, "managed removal encountered an inaccessible or unrepresentable path; remaining files were preserved")}; }

  Result<Unit> register_windows_managed_user_path(const fs::path &installationRoot)
  try
  {
#ifndef _WIN32
    (void)installationRoot;
    return {{}, fail(ErrorCode::unsupported_activation_platform, "Windows user PATH registration requires a Windows host")};
#else
    if (!installationRoot.is_absolute() || installationRoot != installationRoot.lexically_normal() ||
        !ordinary_directory(installationRoot))
      return {{}, fail(ErrorCode::invalid_receipt, "Windows PATH registration requires a managed installation root")};
    InstallationLock installationLock{installationRoot};
    if (!installationLock.valid())
      return {{}, fail(ErrorCode::executable_exposure_failed, "managed installation lock is unavailable for user PATH registration")};
    const auto removal = reject_pending_uninstallation(installationRoot);
    if (!removal.valid()) return removal;
    const auto receiptBytes = read_install_receipt_bytes(installationRoot / "install.toml");
    if (!receiptBytes.valid()) return {{}, receiptBytes.error};
    const auto receipt = parse_install_receipt(*receiptBytes.value);
    if (!receipt.valid() || receipt.value->installKind != InstallKind::managed ||
        receipt.value->host.operatingSystem != "windows" ||
        util::native_path_from_text(receipt.value->installationRoot).lexically_normal() != installationRoot)
      return {{}, fail(ErrorCode::invalid_receipt, "Windows PATH registration does not own this installation")};
    auto directory = installationRoot / "bin"; directory.make_preferred();
    const auto exposed = directory / "vix.exe", active = installationRoot / "current/bin/vix.exe";
    std::error_code error;
    if (!fs::is_regular_file(active, error) || error || !fs::equivalent(exposed, active, error) || error)
      return {{}, fail(ErrorCode::executable_exposure_failed, "managed Windows executable must be published before user PATH registration")};
    const auto record = installationRoot / "user-path.toml";
    const auto status = fs::symlink_status(record, error);
    if (error && error != std::errc::no_such_file_or_directory)
      return {{}, fail(ErrorCode::invalid_receipt, "Windows PATH recovery intent could not be observed")};
    if (!error && fs::exists(status))
    {
      const auto bytes = read_install_receipt_bytes(record, 1024 * 1024);
      if (!bytes.valid()) return {{}, bytes.error};
      const auto parsed = detail::parse_windows_user_path_intent(*bytes.value);
      if (!parsed.valid() || parsed.value->directory != directory.u16string())
        return {{}, fail(ErrorCode::invalid_receipt, "Windows PATH recovery intent belongs to another managed directory or is invalid")};
    }
    return detail::register_windows_user_path(directory.u16string(), [&](const auto &intent) -> Result<Unit> {
      const auto bytes = detail::serialize_windows_user_path_intent(intent);
      if (!bytes.valid()) return {{}, bytes.error};
      auto temporary = record; temporary += ".next";
      const auto retired = retire_installation_metadata(temporary);
      if (!retired.valid()) return retired;
      return publish_installation_metadata(record, *bytes.value);
    });
#endif
  }
  catch (const std::exception &)
  { return {{}, fail(ErrorCode::executable_exposure_failed, "Windows user PATH registration could not be completed; installed files remain available")}; }

  Result<UnmanagedExecutableObservation> inspect_unmanaged_executable(const fs::path &path)
  try
  {
    const auto reject = [](std::string message) -> Result<UnmanagedExecutableObservation>
    { return {{}, fail(ErrorCode::unmanaged_install, std::move(message))}; };
#ifdef _WIN32
    (void)path;
    return reject("unmanaged Windows PATH entries require the Windows installation ownership contract");
#else
    const auto text = util::native_path_text(path);
    if (!path.is_absolute() || path.lexically_normal() != path || text.size() > 16384 ||
        !util::valid_utf8(text) || std::any_of(text.begin(), text.end(), [](unsigned char byte) { return byte < 32 || byte == 127; }))
      return reject("unmanaged executable requires an absolute normalized, bounded path");
    struct stat parent{}, entry{}, target{};
    if (::lstat(path.parent_path().c_str(), &parent) != 0 || !S_ISDIR(parent.st_mode) ||
        parent.st_uid != ::geteuid() || (parent.st_mode & 0022) != 0 ||
        ::lstat(path.c_str(), &entry) != 0 || entry.st_uid != ::geteuid() ||
        (!S_ISREG(entry.st_mode) && !S_ISLNK(entry.st_mode)))
      return reject("unmanaged executable entry must be user-owned; its user-owned parent must not be group/world-writable");
    std::error_code error;
    UnmanagedExecutableObservation result; result.path = path;
    if (S_ISLNK(entry.st_mode))
    {
      result.symbolicTarget = fs::read_symlink(path, error);
      if (error) return reject("unmanaged executable symbolic target could not be observed");
    }
    result.resolvedExecutable = fs::canonical(path, error);
    if (error || ::stat(result.resolvedExecutable.c_str(), &target) != 0 || !S_ISREG(target.st_mode) ||
        target.st_uid != ::geteuid() || (target.st_mode & 0022) != 0 || (target.st_mode & 0100) == 0)
      return reject("unmanaged executable target must be an executable, user-owned regular file");
    auto root = result.resolvedExecutable.parent_path();
    for (unsigned depth = 0; depth < 4 && !root.empty() && root != root.root_path(); ++depth, root = root.parent_path())
    {
      const auto receiptPath = root / "install.toml";
      const auto status = fs::symlink_status(receiptPath, error);
      if (error == std::errc::no_such_file_or_directory) { error.clear(); continue; }
      if (error) return reject("existing installation ownership metadata could not be observed");
      if (!fs::exists(status)) continue;
      const auto bytes = read_install_receipt_bytes(receiptPath);
      if (!bytes.valid()) return reject("existing installation ownership metadata is invalid");
      const auto receipt = parse_install_receipt(*bytes.value);
      if (!receipt.valid() || receipt.value->installKind != InstallKind::archive)
        return reject("managed or externally owned installations must use their existing installation mechanism");
    }
    vix::engine::InputFingerprintSession inputs;
    const auto sha = inputs.sha256_file_identity_bounded(result.resolvedExecutable, maximum_distribution_archive_bytes);
    if (!sha) return reject("unmanaged executable content could not be observed within its budget");
    result.sha256 = *sha; result.bytes = fs::file_size(result.resolvedExecutable, error);
    if (error || result.bytes > maximum_distribution_archive_bytes) return reject("unmanaged executable size changed during observation");
    result.permissions = fs::status(result.resolvedExecutable, error).permissions();
    if (error) return reject("unmanaged executable permissions could not be observed");
    return {std::move(result), {}};
#endif
  }
  catch (const std::exception &)
  { return {{}, fail(ErrorCode::unmanaged_install, "unmanaged executable observation failed")}; }

  Result<Unit> ManagedExecutableExposure::expose(const fs::path &installationRoot, const fs::path &activeExecutable)
  {
#ifdef _WIN32
    if (approvedReplacement_)
      return {{}, fail(ErrorCode::unsupported_activation_platform, "unmanaged Windows PATH replacement is not authorized by the POSIX observation contract")};
    const auto expected = (installationRoot / "current" / "bin" / "vix.exe").lexically_normal();
    if (path_.empty() || !path_.is_absolute() || path_.filename() != L"vix.exe" ||
        !installationRoot.is_absolute() || activeExecutable.lexically_normal() != expected ||
        path_.lexically_normal() != (installationRoot / "bin" / "vix.exe").lexically_normal())
      return {{}, fail(ErrorCode::executable_exposure_failed, "managed Windows executable exposure has inconsistent paths")};
    const auto pointer = path_.parent_path();
    const auto target = expected.parent_path();
    if (pointer == target || pointer == installationRoot)
      return {{}, fail(ErrorCode::executable_exposure_failed, "managed Windows executable exposure collides with its installation")};
    const auto old = detail::read_junction(pointer);
    if (!old.valid()) return {{}, fail(ErrorCode::executable_exposure_failed, old.error->message)};
    if (old.value->has_value())
    {
      if (**old.value == target) return {Unit{}, {}};
      return {{}, fail(ErrorCode::executable_exposure_failed, "refusing to replace an unrelated Windows executable directory")};
    }
    std::error_code error;
    fs::create_directories(pointer.parent_path(), error);
    if (error) return {{}, fail(ErrorCode::executable_exposure_failed, "Windows executable exposure parent could not be created")};
    const auto exposed = detail::replace_junction(pointer, target, {});
    if (!exposed.valid()) return {{}, fail(ErrorCode::executable_exposure_failed, exposed.error->message)};
    return {Unit{}, {}};
#else
    if (path_.empty() || installationRoot.empty() || activeExecutable.empty())
      return {{}, fail(ErrorCode::executable_exposure_failed, "stable executable path is invalid")};
    const auto expectedTarget = (installationRoot / "current" / "bin" / "vix").lexically_normal();
    if (activeExecutable.lexically_normal() != expectedTarget)
      return {{}, fail(ErrorCode::executable_exposure_failed, "PATH exposure must resolve through the managed current pointer")};
    std::error_code ec;
    const auto produced = fs::status(activeExecutable, ec);
    if (ec || !fs::is_regular_file(produced) || (produced.permissions() & fs::perms::owner_exec) == fs::perms::none)
      return {{}, fail(ErrorCode::executable_exposure_failed, "managed executable must be published and executable before PATH exposure")};
    fs::create_directories(path_.parent_path(), ec);
    if (ec)
      return {{}, fail(ErrorCode::executable_exposure_failed, "user executable directory could not be created")};
    const auto desired = fs::absolute(activeExecutable, ec);
    if (ec)
      return {{}, fail(ErrorCode::executable_exposure_failed, "active executable path could not be resolved")};
    const auto status = fs::symlink_status(path_, ec);
    if (!ec && fs::exists(status))
    {
      if (fs::is_symlink(status))
      {
        const auto existing = fs::read_symlink(path_, ec);
        if (!ec && (path_.parent_path() / existing).lexically_normal() == desired.lexically_normal()) return {Unit{}, {}};
      }
      if (!approvedReplacement_ || approvedReplacement_->path != path_)
        return {{}, fail(ErrorCode::executable_exposure_failed, "existing vix PATH entry requires explicit observed replacement approval")};
      InstallationLock exposureLock{path_.parent_path(), ".vix-executable.lock"};
      if (!exposureLock.valid()) return {{}, fail(ErrorCode::executable_exposure_failed, "executable replacement lock is unavailable")};
      const auto current = inspect_unmanaged_executable(path_);
      if (!current.valid() || *current.value != *approvedReplacement_)
        return {{}, fail(ErrorCode::executable_exposure_failed, "unmanaged executable changed after replacement approval")};
      static std::atomic<unsigned long long> sequence{0};
      fs::path stage;
      for (unsigned attempt = 0; attempt < 64; ++attempt)
      {
        stage = path_.parent_path() / (".vix-exposure-" + std::to_string(::getpid()) + "-" + std::to_string(sequence.fetch_add(1)));
        if (fs::create_directory(stage, ec)) break;
        if (ec && ec != std::errc::file_exists) return {{}, fail(ErrorCode::executable_exposure_failed, "executable exposure could not be staged")};
        stage.clear(); ec.clear();
      }
      if (stage.empty()) return {{}, fail(ErrorCode::executable_exposure_failed, "exclusive executable exposure staging is unavailable")};
      detail::OwnedDistributionStage cleanup{stage};
      fs::permissions(stage, fs::perms::owner_all, ec);
      if (ec) return {{}, fail(ErrorCode::executable_exposure_failed, "private executable recovery stage could not be protected")};
      const auto backup = path_.parent_path() / (path_.filename().native() + ".before-vix-managed");
      const auto backupStatus = fs::symlink_status(backup, ec);
      if (ec && ec != std::errc::no_such_file_or_directory)
        return {{}, fail(ErrorCode::executable_exposure_failed, "unmanaged executable recovery path could not be inspected")};
      ec.clear();
      if (!fs::exists(backupStatus))
      {
        if (current.value->symbolicTarget) fs::create_symlink(*current.value->symbolicTarget, backup, ec);
        else
        {
          const auto bytes = detail::read_archive_input(path_, current.value->bytes);
          if (!bytes.valid()) return {{}, fail(ErrorCode::executable_exposure_failed, "unmanaged executable changed while preparing its recovery copy")};
          const auto preparedBackup = stage / "original";
          std::ofstream output(preparedBackup, std::ios::binary); output.write(bytes.value->data(), static_cast<std::streamsize>(bytes.value->size()));
          output.close();
          if (!output.good()) return {{}, fail(ErrorCode::executable_exposure_failed, "unmanaged executable recovery content could not be staged")};
          fs::permissions(preparedBackup, current.value->permissions, ec);
          if (!ec)
          {
            const auto prepared = inspect_unmanaged_executable(preparedBackup);
            if (!prepared.valid() || prepared.value->sha256 != current.value->sha256 || prepared.value->bytes != current.value->bytes)
              return {{}, fail(ErrorCode::executable_exposure_failed, "staged unmanaged recovery content is invalid")};
            fs::create_hard_link(preparedBackup, backup, ec);
          }
        }
        if (ec) return {{}, fail(ErrorCode::executable_exposure_failed, "unmanaged executable recovery copy could not be created")};
      }
      auto saved = inspect_unmanaged_executable(backup);
      if (!saved.valid()) return {{}, fail(ErrorCode::executable_exposure_failed, "unmanaged recovery copy is incomplete or unsafe")};
      saved.value->path = current.value->path;
      if (!current.value->symbolicTarget) saved.value->resolvedExecutable = current.value->resolvedExecutable;
      if (*saved.value != *current.value)
        return {{}, fail(ErrorCode::executable_exposure_failed, "unmanaged recovery copy differs from the approved executable")};
      if (!current.value->symbolicTarget)
      {
        const int file = ::open(backup.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        const bool flushed = file >= 0 && ::fsync(file) == 0;
        if (file >= 0) ::close(file);
        if (!flushed) return {{}, fail(ErrorCode::executable_exposure_failed, "unmanaged recovery content could not be flushed")};
      }
      const int parent = ::open(path_.parent_path().c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
      const bool durable = parent >= 0 && ::fsync(parent) == 0;
      if (parent >= 0) ::close(parent);
      if (!durable) return {{}, fail(ErrorCode::executable_exposure_failed, "unmanaged recovery directory could not be flushed")};
      fs::create_symlink(desired, stage / "vix", ec);
      const auto unchanged = inspect_unmanaged_executable(path_);
      if (ec || !unchanged.valid() || *unchanged.value != *current.value)
        return {{}, fail(ErrorCode::executable_exposure_failed, "unmanaged executable changed before atomic PATH replacement")};
      fs::rename(stage / "vix", path_, ec);
      if (ec) return {{}, fail(ErrorCode::executable_exposure_failed, "atomic executable PATH replacement failed; original recovery copy is preserved")};
      return {Unit{}, {}};
    }
    if (ec != std::errc::no_such_file_or_directory && ec)
      return {{}, fail(ErrorCode::executable_exposure_failed, "PATH entry could not be inspected")};
    ec.clear();
    fs::create_symlink(desired, path_, ec);
    if (ec)
      return {{}, fail(ErrorCode::executable_exposure_failed, "stable PATH symlink could not be created")};
    return {Unit{}, {}};
#endif
  }

  Result<BootstrapOutcome> ManagedInstallerRuntime::install(const fs::path &installationRoot,
                                                            const ReleaseTrustStore &trustStore,
                                                            const fs::path &exposedExecutable,
                                                            const HostPlatform &host,
                                                            const std::string &channel)
  try
  {
    const auto canonicalHost = parse_host_platform(host.canonical());
    const auto rootText = util::native_path_text(installationRoot);
    const auto exposedText = util::native_path_text(exposedExecutable);
    if (installationRoot.empty() || !installationRoot.is_absolute() ||
        installationRoot != installationRoot.lexically_normal() || exposedExecutable.empty() ||
        !exposedExecutable.is_absolute() || trustStore.keys.empty() ||
        !util::valid_utf8(rootText) || !util::valid_utf8(exposedText) ||
        rootText.find('\0') != rootText.npos || exposedText.find('\0') != exposedText.npos ||
        !canonicalHost.valid() || *canonicalHost.value != host || channel.empty())
      return {{}, fail(ErrorCode::invalid_value, "managed installation inputs are invalid")};
#ifdef _WIN32
    auto nativeRoot = installationRoot; nativeRoot.make_preferred();
    if (!detail::local_junction_target(nativeRoot.u16string()))
      return {{}, fail(ErrorCode::unsupported_activation_platform, "managed Windows installation requires an absolute local drive path")};
#endif
    std::error_code ec;
    const auto rootStatus = fs::symlink_status(installationRoot, ec);
    if (!ec && fs::exists(rootStatus) && (fs::is_symlink(rootStatus) || !fs::is_directory(rootStatus)))
      return {{}, fail(ErrorCode::staging_failed, "managed installation root must be a real directory")};
    if (ec != std::errc::no_such_file_or_directory && ec)
      return {{}, fail(ErrorCode::staging_failed, "managed installation root could not be inspected")};
#ifdef _WIN32
    const auto attributes = GetFileAttributesW(installationRoot.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
      return {{}, fail(ErrorCode::staging_failed, "managed installation root must not be a Windows reparse point")};
#endif
    ec.clear();
    fs::create_directories(installationRoot, ec);
    if (ec) return {{}, fail(ErrorCode::staging_failed, "managed installation root could not be created")};
    std::optional<InstallationLock> installationLock;
    installationLock.emplace(installationRoot);
    if (!installationLock->valid())
      return {{}, fail(ErrorCode::activation_failed, "installation lock is unavailable or unsafe")};
    const auto removal = reject_pending_uninstallation(installationRoot);
    if (!removal.valid()) return {{}, removal.error};
    const auto receiptStatus = fs::symlink_status(installationRoot / "install.toml", ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
      return {{}, fail(ErrorCode::invalid_receipt, "existing installation receipt could not be inspected")};
    ec.clear();
    const auto intentPath = installationRoot / "install.pending.toml";
    std::optional<detail::InstallationIntent> pending;
    const auto intentStatus = fs::symlink_status(intentPath, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
      return {{}, fail(ErrorCode::invalid_receipt, "pending installation metadata could not be inspected")};
    ec.clear();
    if (fs::exists(intentStatus))
    {
      const auto bytes = read_install_receipt_bytes(intentPath, detail::maximum_installation_intent_bytes);
      if (!bytes.valid()) return {{}, bytes.error};
      const auto intent = detail::parse_installation_intent(*bytes.value);
      if (!intent.valid()) return {{}, intent.error};
      if (intent.value->root != rootText || intent.value->executable != exposedText ||
          intent.value->host != host.canonical() || intent.value->channel != channel)
        return {{}, fail(ErrorCode::invalid_receipt, "pending installation belongs to a different root, executable, host or channel")};
      pending = *intent.value;
    }
    std::optional<InstallReceipt> interruptedReceipt;
    if (fs::exists(receiptStatus) && pending)
    {
      const auto bytes = read_install_receipt_bytes(installationRoot / "install.toml");
      if (!bytes.valid()) return {{}, bytes.error};
      const auto receipt = parse_install_receipt(*bytes.value);
      if (!receipt.valid()) return {{}, receipt.error};
      if (receipt.value->installKind == InstallKind::external)
        return {{}, fail(ErrorCode::externally_managed, "this installation belongs to an external manager; use that manager")};
      if (receipt.value->installKind != InstallKind::managed || receipt.value->generation != "current" ||
          receipt.value->installationRoot != rootText || receipt.value->host != host || receipt.value->channel != channel)
        return {{}, fail(ErrorCode::invalid_receipt, "interrupted installation receipt has inconsistent ownership or context")};
      interruptedReceipt = *receipt.value;
    }
    if (fs::exists(receiptStatus) && !pending)
    {
      // The official installer shares the existing verified transaction. It
      // never launches or extends the experimental public upgrade command.
      installationLock.reset();
      UpgradeRuntime transaction{source_, fetcher_, extractor_, activator_};
      const auto installed = transaction.run_with_trust(installationRoot / "install.toml", {},
                                                        &trustStore, host, channel);
      if (!installed.valid()) return {{}, installed.error};
      if (installed.value->kind == RuntimeOutcomeKind::externally_managed)
        return {{}, fail(ErrorCode::externally_managed, "this installation belongs to an external manager; use that manager")};
      if (installed.value->kind == RuntimeOutcomeKind::unmanaged_install || !installed.value->version)
        return {{}, fail(ErrorCode::unmanaged_install, "the existing receipt does not authorize managed replacement")};
      const auto exposed = exposure_.expose(installationRoot, installationRoot / "current" / "bin" /
          (host.operatingSystem == "windows" ? "vix.exe" : "vix"));
      if (!exposed.valid()) return {{}, exposed.error};
      return {BootstrapOutcome{*installed.value->version, installationRoot, exposedExecutable}, {}};
    }
    auto current = activator_.current_version();
    if (!current.valid()) return {{}, current.error};
    if (current.value->has_value() && !pending)
      return {{}, fail(ErrorCode::already_installed, "an active installation without a valid receipt cannot be overwritten")};

    // Resume the original signed candidate, even if the latest release has
    // changed. The current trust policy is always applied again on recovery.
    auto signedManifest = pending ? Result<SignedReleaseManifest>{pending->candidate, {}} : source_.fetch(channel);
    if (!signedManifest.valid())
      return {{}, signedManifest.error};
    auto verified = verify_release_manifest(signedManifest.value->manifestText, signedManifest.value->signature, trustStore, "current");
    if (!verified.valid())
      return {{}, verified.error};
    const auto &manifest = verified.value->manifest();
    if (manifest.channel != channel)
      return {{}, fail(ErrorCode::channel_mismatch, "signed release channel differs from requested channel")};
    // Host bootstrap installs exactly one host artifact. Signed optional
    // components are not part of that transaction and are deliberately left
    // untouched. Component kinds without an explicitly separate installation
    // contract remain fail-closed.
    if (std::any_of(manifest.components.begin(), manifest.components.end(), [](const ReleaseComponent &component)
                    { return component.kind != ComponentKind::target_sdk; }))
      return {{}, fail(ErrorCode::unsupported_components, "bootstrap cannot install non-target-SDK release components")};
    const auto artifactIt = std::find_if(manifest.artifacts.begin(), manifest.artifacts.end(),
                                         [&](const ReleaseArtifact &artifact) { return artifact.host == host; });
    if (artifactIt == manifest.artifacts.end())
      return {{}, fail(ErrorCode::unsupported_host_artifact, "release has no exact artifact for this host")};
    const auto version = version_string(manifest.version);
    if (interruptedReceipt && interruptedReceipt->version != manifest.version)
      return {{}, fail(ErrorCode::invalid_receipt, "interrupted receipt differs from its signed candidate")};
    if (current.value->has_value() && **current.value != version)
      return {{}, fail(ErrorCode::invalid_receipt, "active version differs from the interrupted installation candidate")};
    const auto layout = installation_layout(installationRoot, version);
    if (!layout.valid())
      return {{}, layout.error};

    const auto staging = installationRoot / "staging" / version;
    const auto stagingParent = fs::symlink_status(installationRoot / "staging", ec);
    if (!ec && fs::is_symlink(stagingParent))
      return {{}, fail(ErrorCode::staging_failed, "staging parent must not be a symlink")};
    if (ec != std::errc::no_such_file_or_directory && ec)
      return {{}, fail(ErrorCode::staging_failed, "staging parent could not be inspected")};
#ifdef _WIN32
    if (fs::exists(stagingParent) && !ordinary_directory(installationRoot / "staging"))
      return {{}, fail(ErrorCode::staging_failed, "managed staging parent must not be a Windows reparse point")};
#endif
    ec.clear();
    const auto stageStatus = fs::symlink_status(staging, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
      return {{}, fail(ErrorCode::staging_failed, "version staging path could not be inspected")};
    ec.clear();
    if (fs::exists(stageStatus))
    {
      if (!pending || !ordinary_directory(staging))
        return {{}, fail(ErrorCode::staging_failed, "version staging path is not owned by this installation transaction")};
      const auto retired = detail::retire_owned_installation_tree(staging);
      if (!retired.valid()) return {{}, retired.error};
    }
    const auto retiredTemp = retire_installation_metadata(installationRoot / "install.pending.toml.next");
    if (!retiredTemp.valid()) return {{}, retiredTemp.error};
    const auto retiredReceiptTemp = clear_interrupted_receipt_temp(installationRoot);
    if (!retiredReceiptTemp.valid()) return {{}, retiredReceiptTemp.error};
    if (!pending)
    {
      const auto bytes = detail::serialize_installation_intent(
          {rootText, exposedText, host.canonical(), channel, *signedManifest.value});
      if (!bytes.valid()) return {{}, bytes.error};
      const auto published = publish_installation_metadata(intentPath, *bytes.value);
      if (!published.valid()) return {{}, published.error};
    }
    fs::create_directories(staging, ec);
    if (ec)
      return {{}, fail(ErrorCode::staging_failed, "version staging directory could not be created")};
    const auto archive = fetcher_.fetch(artifactIt->location, staging / "release.archive");
    if (!archive.valid())
    {
      (void)detail::retire_owned_installation_tree(staging);
      return {{}, archive.error};
    }
    const auto archiveSize = fs::file_size(*archive.value, ec);
    if (ec || archiveSize > maximum_distribution_archive_bytes || (artifactIt->size && archiveSize != *artifactIt->size))
    {
      (void)detail::retire_owned_installation_tree(staging);
      return {{}, fail(ErrorCode::artifact_digest_mismatch, "downloaded artifact size is invalid or differs from signed metadata")};
    }
    const auto input = detail::read_archive_input(*archive.value, archiveSize);
    if (!input.valid())
    {
      (void)detail::retire_owned_installation_tree(staging);
      return {{}, input.error};
    }
    const auto &bytes = *input.value;
    if (bytes.size() != archiveSize || !verify_distribution_artifact(bytes, artifactIt->digest).valid())
    {
      (void)detail::retire_owned_installation_tree(staging);
      return {{}, fail(ErrorCode::artifact_digest_mismatch, "downloaded artifact differs from signed size or digest")};
    }
    const auto extracted = extractor_.extract_verified_bytes(artifactIt->archive, bytes, staging / "unpacked");
    if (!extracted.valid())
    {
      (void)detail::retire_owned_installation_tree(staging);
      return {{}, extracted.error};
    }
    const auto executablePath = *extracted.value / "bin" / (host.operatingSystem == "windows" ? "vix.exe" : "vix");
    const auto executableStatus = fs::symlink_status(executablePath, ec);
    if (ec || !fs::is_regular_file(executableStatus) ||
        !fs::is_directory(*extracted.value / "share" / "vix", ec) || ec)
    {
      (void)detail::retire_owned_installation_tree(staging);
      return {{}, fail(ErrorCode::invalid_distribution, "release is missing bin/vix or share/vix")};
    }
#ifndef _WIN32
    if ((executableStatus.permissions() & fs::perms::owner_exec) == fs::perms::none)
    {
      (void)detail::retire_owned_installation_tree(staging);
      return {{}, fail(ErrorCode::invalid_distribution, "release bin/vix is not executable")};
    }
#endif
    fs::create_directories(layout.value->versions, ec);
    if (ec)
    {
      (void)detail::retire_owned_installation_tree(staging);
      return {{}, fail(ErrorCode::staging_failed, "version directory could not be created")};
    }
    if (!ordinary_directory(layout.value->versions))
    {
      (void)detail::retire_owned_installation_tree(staging);
      return {{}, fail(ErrorCode::staging_failed, "versions directory is invalid or symlinked")};
    }
    const auto promoted = promote_release_tree(*extracted.value, layout.value->versionRoot);
    if (!promoted.valid())
    {
      (void)detail::retire_owned_installation_tree(staging);
      return {{}, promoted.error};
    }
    RemoveTreeOnExit versionCleanup{layout.value->versionRoot, *promoted.value};
    const auto ownership = publish_version_ownership(installationRoot, version, host, artifactIt->digest);
    if (!ownership.valid()) return {{}, ownership.error};
    const InstallReceipt receipt{1, "current", manifest.version, host, channel, InstallKind::managed, {}, rootText};
    const auto activated = activator_.activate(version);
    if (!activated.valid())
    {
      const auto restored = activator_.rollback(*current.value);
      (void)detail::retire_owned_installation_tree(staging);
      if (!restored.valid())
      {
        versionCleanup.release();
        return {{}, fail(ErrorCode::rollback_failed, "activation failed and the active installation could not be restored")};
      }
      return {{}, activated.error};
    }
    // First installation uses the same exclusive, flushed atomic receipt
    // publication as replacement. Never certify a version before activation.
    const auto published = publish_install_receipt(layout.value->receipt, receipt);
    if (!published.valid())
    {
      const auto restored = activator_.rollback(*current.value);
      (void)detail::retire_owned_installation_tree(staging);
      if (!restored.valid())
      {
        versionCleanup.release();
        return {{}, fail(ErrorCode::rollback_failed, "receipt publication failed and activation could not be restored")};
      }
      return {{}, published.error};
    }
    const auto exposed = exposure_.expose(installationRoot, layout.value->current / "bin" /
        (host.operatingSystem == "windows" ? "vix.exe" : "vix"));
    if (!exposed.valid())
    {
      const auto restored = activator_.rollback(*current.value);
      (void)detail::retire_owned_installation_tree(staging);
      if (!restored.valid())
      {
        versionCleanup.release();
        return {{}, fail(ErrorCode::rollback_failed, "PATH exposure failed and the active installation could not be restored")};
      }
      if (!interruptedReceipt)
      {
        fs::remove(layout.value->receipt, ec);
        if (ec) return {{}, fail(ErrorCode::rollback_failed,
            "PATH exposure failed and the incomplete receipt could not be retired; the signed recovery candidate is retained")};
      }
      return {{}, exposed.error};
    }
    versionCleanup.release();
    const auto retiredStage = detail::retire_owned_installation_tree(staging);
    if (!retiredStage.valid()) return {{}, retiredStage.error};
    const auto retiredIntent = retire_installation_metadata(intentPath);
    if (!retiredIntent.valid()) return {{}, retiredIntent.error};
    return {BootstrapOutcome{version, installationRoot, exposedExecutable}, {}};
  }
  catch (const fs::filesystem_error &)
  { return {{}, fail(ErrorCode::invalid_value, "installation contains a filesystem path that cannot be represented safely")}; }

  Result<SignedReleaseManifest> HttpsReleaseManifestSource::fetch(const std::string &channel)
  {
    const auto it = config_.channels.find(channel);
    if (it == config_.channels.end())
      return {{}, fail(ErrorCode::release_source_missing, "no release source is configured for the installation channel")};
    auto manifest = get_metadata(it->second.manifest, ErrorCode::manifest_fetch_failed);
    if (!manifest.valid())
      return {{}, manifest.error};
    auto signatureText = get_metadata(it->second.signature, ErrorCode::signature_fetch_failed);
    if (!signatureText.valid())
      return {{}, signatureText.error};
    auto signature = parse_signature_envelope(*signatureText.value);
    if (!signature.valid())
      return {{}, fail(ErrorCode::signature_fetch_failed, "release signature envelope is malformed")};
    return {SignedReleaseManifest{std::move(*manifest.value), std::move(*signature.value)}, {}};
  }

  Result<fs::path> HttpsDistributionArtifactFetcher::fetch(const std::string &location, const fs::path &stagingPath)
  {
    if (!https_url(location) || stagingPath.empty() || maximumBytes_ == 0)
      return path_error(ErrorCode::artifact_fetch_failed, "artifact location or staging path is invalid");
    std::error_code ec;
    fs::create_directories(stagingPath.parent_path(), ec);
    if (ec)
      return path_error(ErrorCode::artifact_fetch_failed, "artifact staging directory could not be created");
    const auto partial = fs::path{stagingPath.string() + ".part"};
    std::string current = location;
    for (std::size_t redirects = 0; redirects <= 5; ++redirects)
    {
      try
      {
        vix::requests::RequestOptions options;
        options.follow_redirects = false;
        options.max_redirects = 0;
        options.verify_tls = true;
        options.set_timeout(std::chrono::seconds(120));
        options.headers.set("Accept-Encoding", "identity");
        std::optional<std::string> redirect;
        int status = 0;
        std::uint64_t amount = 0;
        bool tooLarge = false;
        std::ofstream output;
        options.response_head_sink = [&](int responseStatus, const vix::requests::Headers &headers)
        {
          status = responseStatus;
          if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
            redirect = headers.get("Location");
          if (status == 200)
          {
            output.open(partial, std::ios::binary | std::ios::trunc);
            if (!output)
              tooLarge = true;
          }
          if (const auto encoding = headers.get("Content-Encoding"); encoding && *encoding != "identity")
            tooLarge = true;
          if (const auto length = headers.get("Content-Length"))
          {
            try
            {
              if (std::stoull(*length) > maximumBytes_)
                tooLarge = true;
            }
            catch (const std::exception &)
            {
              tooLarge = true;
            }
          }
        };
        options.body_sink = [&](std::span<const std::byte> chunk)
        {
          if (status != 200 || tooLarge)
            return;
          const auto size = static_cast<std::uint64_t>(chunk.size());
          if (amount > maximumBytes_ || size > maximumBytes_ - amount)
          {
            tooLarge = true;
            throw std::runtime_error("artifact exceeds configured download bound");
          }
          output.write(reinterpret_cast<const char *>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
          if (!output)
            throw std::runtime_error("artifact staging write failed");
          amount += size;
        };
        vix::requests::Client client;
        const auto response = client.get(current, std::move(options));
        output.close();
        status = response.status_code();
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
        {
          if (!redirect || redirects == 5)
            break;
          try
          {
            const auto target = vix::requests::resolve_url_reference(vix::requests::Url::parse(current), *redirect);
            if (!https_url(target))
              break;
            current = target;
            continue;
          }
          catch (const std::exception &)
          {
            break;
          }
        }
        if (status != 200 || tooLarge || amount == 0 || !output)
          break;
        fs::rename(partial, stagingPath, ec);
        if (ec)
          break;
        return {stagingPath, {}};
      }
      catch (const std::exception &)
      {
        break;
      }
    }
    fs::remove(partial, ec);
    return path_error(ErrorCode::artifact_fetch_failed, "artifact download failed, exceeded its bound, or left HTTPS");
  }

  Result<std::optional<std::string>> ManagedInstallationActivator::current_version()
  try
  {
#if defined(_WIN32)
    const auto pointer = detail::read_junction(root_ / "current");
    if (!pointer.valid()) return {{}, pointer.error};
    if (!pointer.value->has_value()) return {std::optional<std::string>{}, {}};
    const auto &target = **pointer.value;
    const auto version = util::native_path_text(target.filename());
    if (target.parent_path() != root_ / "versions" || !parse_path_version(version))
      return {{}, fail(ErrorCode::activation_failed, "managed Windows pointer does not reference its version directory")};
    if (!ordinary_directory(root_ / "versions") || !ordinary_directory(target))
      return {{}, fail(ErrorCode::activation_failed, "managed Windows pointer target is missing or not an immutable version directory")};
    return {std::optional<std::string>{version}, {}};
#else
    std::error_code ec;
    const auto pointer = root_ / "current";
    const auto status = fs::symlink_status(pointer, ec);
    if ((ec == std::errc::no_such_file_or_directory) || status.type() == fs::file_type::not_found)
      return {std::optional<std::string>{}, {}};
    if (ec || !fs::is_symlink(status))
      return {{}, fail(ErrorCode::activation_failed, "managed current pointer is missing or invalid")};
    const auto target = fs::read_symlink(pointer, ec).lexically_normal();
    if (ec || target.parent_path() != fs::path{"versions"} || !parse_path_version(target.filename().string()))
      return {{}, fail(ErrorCode::activation_failed, "managed current pointer does not reference a version directory")};
    const auto versionStatus = fs::symlink_status(root_ / target, ec);
    if (ec || !fs::is_directory(versionStatus) || fs::is_symlink(versionStatus))
      return {{}, fail(ErrorCode::activation_failed, "managed current pointer does not reference a version directory")};
    return {std::optional<std::string>{target.filename().string()}, {}};
#endif
  }
  catch (const fs::filesystem_error &)
  { return {{}, fail(ErrorCode::activation_failed, "managed activation path cannot be represented safely")}; }

  Result<Unit> ManagedInstallationActivator::activate(const std::string &version)
  {
#if defined(_WIN32)
    if (!root_.is_absolute() || !parse_path_version(version))
      return {{}, fail(ErrorCode::activation_failed, "managed Windows activation root or version is invalid")};
    const auto target = root_ / "versions" / version;
    if (!ordinary_directory(root_ / "versions") || !ordinary_directory(target))
      return {{}, fail(ErrorCode::activation_failed, "Windows activation target version is unavailable or unsafe")};
    const auto current = current_version();
    if (!current.valid()) return {{}, current.error};
    std::optional<fs::path> previous;
    if (current.value->has_value()) previous = root_ / "versions" / **current.value;
    return detail::replace_junction(root_ / "current", target, previous);
#else
    if (!parse_path_version(version))
      return {{}, fail(ErrorCode::activation_failed, "activation version is invalid")};
    std::error_code ec;
    const auto targetStatus = fs::symlink_status(root_ / "versions" / version, ec);
    if (ec || !fs::is_directory(targetStatus) || fs::is_symlink(targetStatus))
      return {{}, fail(ErrorCode::activation_failed, "activation target version is not installed")};
    fs::create_directories(root_, ec);
    if (ec)
      return {{}, fail(ErrorCode::activation_failed, "managed installation root is unavailable")};
    const auto next = root_ / "current.next";
    fs::remove(next, ec);
    ec.clear();
    fs::create_directory_symlink(fs::path{"versions"} / version, next, ec);
    if (ec)
      return {{}, fail(ErrorCode::activation_failed, "temporary activation pointer could not be created")};
    fs::rename(next, root_ / "current", ec);
    if (ec)
    {
      fs::remove(next, ec);
      return {{}, fail(ErrorCode::activation_failed, "atomic activation pointer replacement failed")};
    }
    return {Unit{}, {}};
#endif
  }

  Result<Unit> ManagedInstallationActivator::rollback(const std::optional<std::string> &previousVersion)
  {
#if defined(_WIN32)
    if (previousVersion)
    {
      const auto restored = activate(*previousVersion);
      if (!restored.valid()) return {{}, fail(ErrorCode::rollback_failed, restored.error->message)};
      return restored;
    }
    const auto current = current_version();
    if (!current.valid()) return {{}, fail(ErrorCode::rollback_failed, current.error->message)};
    if (!current.value->has_value()) return {Unit{}, {}};
    return detail::remove_junction(root_ / "current", root_ / "versions" / **current.value);
#else
    if (!previousVersion)
    {
      std::error_code ec;
      const auto pointer = root_ / "current";
      const auto status = fs::symlink_status(pointer, ec);
      if (ec == std::errc::no_such_file_or_directory || status.type() == fs::file_type::not_found)
        return {Unit{}, {}};
      if (ec || !fs::is_symlink(status))
        return {{}, fail(ErrorCode::rollback_failed, "initial activation pointer could not be safely removed")};
      fs::remove(pointer, ec);
      if (ec)
        return {{}, fail(ErrorCode::rollback_failed, "initial activation pointer could not be removed")};
      return {Unit{}, {}};
    }
    auto restored = activate(*previousVersion);
    if (!restored.valid())
      return {{}, fail(ErrorCode::rollback_failed, "previous managed version could not be reactivated")};
    return restored;
#endif
  }

  Result<RuntimeOutcome> UpgradeRuntime::run(const fs::path &receiptPath, const fs::path &trustStorePath, const HostPlatform &host)
  {
    return run_with_trust(receiptPath, trustStorePath, nullptr, host);
  }

  Result<RuntimeOutcome> UpgradeRuntime::run_with_trust(const fs::path &receiptPath,
      const fs::path &trustStorePath, const ReleaseTrustStore *providedTrust,
      const HostPlatform &host, std::string_view requiredChannel)
  {
    auto initialReceiptBytes = read_install_receipt_bytes(receiptPath);
    if (!initialReceiptBytes.valid())
      return {{}, initialReceiptBytes.error};
    auto parsedReceipt = parse_install_receipt(*initialReceiptBytes.value);
    if (!parsedReceipt.valid())
      return {{}, parsedReceipt.error};
    auto receipt = std::move(*parsedReceipt.value);
    if (receipt.installKind == InstallKind::external)
      return {RuntimeOutcome{RuntimeOutcomeKind::externally_managed, receipt.externalOwner, {}}, {}};
    if (receipt.installKind != InstallKind::managed)
      return {RuntimeOutcome{RuntimeOutcomeKind::unmanaged_install, {}, {}}, {}};
    if (receipt.generation != "current")
      return {{},
              fail(ErrorCode::wrong_generation,
                   "this Vix distribution generation cannot self-upgrade")};
    const fs::path root = util::native_path_from_text(receipt.installationRoot);
    std::error_code fileError;
    const auto absoluteReceipt = fs::absolute(receiptPath, fileError);
    if (root.empty() || !root.is_absolute() || root != root.lexically_normal() || fileError ||
        absoluteReceipt.lexically_normal() != (root / "install.toml").lexically_normal())
      return {
          {},
          fail(ErrorCode::invalid_receipt, "managed installation receipt path is inconsistent")};
    const auto rootStatus = fs::symlink_status(root, fileError);
    if (fileError || !fs::is_directory(rootStatus) || fs::is_symlink(rootStatus))
      return {
          {},
          fail(ErrorCode::invalid_receipt, "managed installation root is unavailable or unsafe")};
#ifdef _WIN32
    const DWORD rootAttributes = GetFileAttributesW(root.c_str());
    if (rootAttributes == INVALID_FILE_ATTRIBUTES ||
        (rootAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) !=
            FILE_ATTRIBUTE_DIRECTORY)
      return {
          {},
          fail(ErrorCode::invalid_receipt, "managed installation root is unavailable or unsafe")};
#endif
    InstallationLock upgradeLock{root};
    if (!upgradeLock.valid())
      return {{},
              fail(ErrorCode::activation_failed,
                   "another upgrade is active or the upgrade lock is unsafe")};
    const auto removal = reject_pending_uninstallation(root);
    if (!removal.valid()) return {{}, removal.error};
    const auto cleanedStaging = clear_interrupted_upgrade_staging(root);
    if (!cleanedStaging.valid())
      return {{}, cleanedStaging.error};
    const auto cleanedReceiptTemp = clear_interrupted_receipt_temp(root);
    if (!cleanedReceiptTemp.valid())
      return {{}, cleanedReceiptTemp.error};
    auto refreshedBytes = read_install_receipt_bytes(receiptPath);
    if (!refreshedBytes.valid())
      return {{},
              fail(ErrorCode::invalid_receipt,
                   "installation receipt changed while waiting for the upgrade lock")};
    auto refreshedReceipt = parse_install_receipt(*refreshedBytes.value);
    if (!refreshedReceipt.valid() || refreshedReceipt.value->installationRoot != util::native_path_text(root) ||
        refreshedReceipt.value->installKind != InstallKind::managed)
      return {{},
              fail(ErrorCode::invalid_receipt,
                   "installation receipt changed while waiting for the upgrade lock")};
    receipt = std::move(*refreshedReceipt.value);
    if (!requiredChannel.empty() && receipt.channel != requiredChannel)
      return {{}, fail(ErrorCode::channel_mismatch, "installer channel differs from the existing managed installation")};
    auto active = activator_.current_version();
    if (!active.valid())
      return {{}, active.error};
    if (!active.value->has_value())
      return {{}, fail(ErrorCode::invalid_receipt, "managed installation has no active version pointer")};
    const std::string oldVersion = **active.value;
    // The atomically switched current pointer is the active-version authority.
    const auto activeVersion = parse_path_version(oldVersion);
    if (!activeVersion)
      return {{}, fail(ErrorCode::invalid_receipt, "active version pointer is invalid")};
    const bool receiptVersionStale = receipt.version != *activeVersion;
    receipt.version = *activeVersion;

    auto signedManifest = source_.fetch(receipt.channel);
    if (!signedManifest.valid())
      return {{}, signedManifest.error};
    std::optional<ReleaseTrustStore> loadedTrust;
    if (providedTrust == nullptr)
    {
      auto trust = load_release_trust_store(trustStorePath);
      if (!trust.valid()) return {{}, trust.error};
      loadedTrust = std::move(*trust.value);
      providedTrust = &*loadedTrust;
    }
    auto verified = verify_release_manifest(signedManifest.value->manifestText,
        signedManifest.value->signature, *providedTrust, "current");
    if (!verified.valid())
      return {{}, verified.error};
    // `vix upgrade` is intentionally a host-installation operation. Optional
    // target SDK components in the same signed release are not selected or
    // installed by this transaction. Unknown component kinds remain rejected.
    if (std::any_of(verified.value->manifest().components.begin(), verified.value->manifest().components.end(),
                    [](const ReleaseComponent &component)
                    { return component.kind != ComponentKind::target_sdk; }))
      return {{}, fail(ErrorCode::unsupported_components, "host upgrade cannot install non-target-SDK release components")};
    auto plan = plan_upgrade(receipt, *verified.value, host);
    if (!plan.valid())
      return {{}, plan.error};
    if (plan.value->kind == PlanKind::already_current)
    {
      if (receiptVersionStale)
      {
        const auto synchronized = publish_install_receipt(receiptPath, receipt);
        if (!synchronized.valid())
          return {{}, synchronized.error};
      }
      return {RuntimeOutcome{RuntimeOutcomeKind::already_current, {}, oldVersion}, {}};
    }
    if (plan.value->kind == PlanKind::externally_managed)
      return {RuntimeOutcome{RuntimeOutcomeKind::externally_managed, plan.value->externalOwner, {}}, {}};
    if (plan.value->kind == PlanKind::archive_installation)
      return {RuntimeOutcome{RuntimeOutcomeKind::unmanaged_install, {}, {}}, {}};
    if (plan.value->kind != PlanKind::upgrade_available || !plan.value->artifact)
    {
      const auto code = plan.value->kind == PlanKind::unsupported_host   ? ErrorCode::unsupported_host_artifact
                        : plan.value->kind == PlanKind::channel_mismatch ? ErrorCode::channel_mismatch
                                                                         : ErrorCode::no_newer_release;
      return {{}, fail(code, "no applicable newer release artifact is available")};
    }

    const auto newVersion = version_string(plan.value->to);
    const auto layout = installation_layout(root, newVersion);
    if (!layout.valid())
      return {{}, layout.error};
    std::error_code ec;
    const auto staging = root / "staging" / newVersion;
    fs::create_directories(staging.parent_path(), ec);
    if (ec || !ordinary_directory(staging.parent_path()))
      return {{}, fail(ErrorCode::staging_failed, "distribution staging parent is invalid or symlinked")};
    const auto stageStatus = fs::symlink_status(staging, ec);
    if (!ec && fs::is_symlink(stageStatus))
      return {{}, fail(ErrorCode::staging_failed, "version staging path must not be a symlink")};
    ec.clear();
    const auto retiredStage = detail::retire_owned_installation_tree(staging);
    if (!retiredStage.valid()) return {{}, retiredStage.error};
    fs::create_directories(staging, ec);
    if (ec)
      return {{}, fail(ErrorCode::staging_failed, "version staging directory could not be created")};
    const RemoveTreeOnExit stagingCleanup{staging};
    const auto archive = fetcher_.fetch(plan.value->artifact->location, staging / "release.archive");
    if (!archive.valid())
      return {{}, archive.error};
    const auto archiveSize = fs::file_size(*archive.value, ec);
    if (ec || archiveSize > maximum_distribution_archive_bytes ||
        (plan.value->artifact->size && archiveSize != *plan.value->artifact->size))
      return {{}, fail(ErrorCode::artifact_digest_mismatch, "downloaded artifact size is invalid or differs from the signed manifest")};
    const auto input = detail::read_archive_input(*archive.value, archiveSize);
    if (!input.valid())
      return {{}, input.error};
    const auto &bytes = *input.value;
    if (bytes.size() != archiveSize || !verify_distribution_artifact(bytes, plan.value->artifact->digest).valid())
      return {{}, fail(ErrorCode::artifact_digest_mismatch, "downloaded artifact differs from its signed size or digest")};
    const auto extractedDir = staging / "root";
    fs::create_directories(extractedDir, ec);
    if (ec)
      return {{}, fail(ErrorCode::staging_failed, "extraction staging directory could not be created")};
    const auto extracted = extractor_.extract_verified_bytes(plan.value->artifact->archive, bytes, extractedDir);
    if (!extracted.valid())
      return {{}, extracted.error};
    const auto executablePath = *extracted.value / "bin" / (host.operatingSystem == "windows" ? "vix.exe" : "vix");
    const auto executableStatus = fs::symlink_status(executablePath, ec);
    if (ec || !fs::is_regular_file(executableStatus) ||
        !fs::is_directory(*extracted.value / "share" / "vix", ec) || ec)
      return {{}, fail(ErrorCode::invalid_distribution, "release is missing bin/vix or share/vix")};
#ifndef _WIN32
    if ((executableStatus.permissions() & fs::perms::owner_exec) == fs::perms::none)
      return {{}, fail(ErrorCode::invalid_distribution, "release bin/vix is not executable")};
#endif
    fs::create_directories(layout.value->versions, ec);
    if (ec || !ordinary_directory(layout.value->versions))
      return {{}, fail(ErrorCode::staging_failed, "version directory could not be created")};
    const auto promoted = promote_release_tree(*extracted.value, layout.value->versionRoot);
    if (!promoted.valid()) return {{}, promoted.error};
    RemoveTreeOnExit versionCleanup{layout.value->versionRoot, *promoted.value};
    const auto ownership = publish_version_ownership(root, newVersion, host, plan.value->artifact->digest);
    if (!ownership.valid()) return {{}, ownership.error};
    auto activated = activator_.activate(newVersion);
    if (!activated.valid())
    {
      auto rollback = activator_.rollback(oldVersion);
      if (!rollback.valid())
      {
        versionCleanup.release();
        return {{}, fail(ErrorCode::rollback_failed, "activation failed and previous version restoration failed")};
      }
      return {{}, fail(ErrorCode::activation_failed, "activation failed; previous version restored")};
    }
    receipt.version = plan.value->to;
    const auto receiptPublished = publish_install_receipt(receiptPath, receipt);
    if (!receiptPublished.valid())
    {
      auto rollback = activator_.rollback(oldVersion);
      if (!rollback.valid())
      {
        versionCleanup.release();
        return {{},
                fail(ErrorCode::rollback_failed,
                     "receipt publication failed and previous version restoration failed")};
      }
      return {{}, receiptPublished.error};
    }
    versionCleanup.release();
    return {RuntimeOutcome{RuntimeOutcomeKind::upgraded, {}, newVersion}, {}};
  }
  Result<TargetSdkInstallOutcome> TargetSdkInstallRuntime::install(
      const fs::path &componentRoot, const fs::path &trustStorePath,
      const TargetPlatform &target, const std::string &channel)
  {
    const auto canonicalTarget = parse_target_platform(target.triple);
    if (componentRoot.empty() || !componentRoot.is_absolute() ||
        componentRoot != componentRoot.lexically_normal() || !canonicalTarget.valid() ||
        !qualified_target_sdk(target.triple) ||
        *canonicalTarget.value != target || channel.empty())
      return {{}, fail(ErrorCode::invalid_value, "target SDK installation inputs are invalid")};

    const auto signedManifest = source_.fetch(channel);
    if (!signedManifest.valid()) return {{}, signedManifest.error};
    const auto trust = load_release_trust_store(trustStorePath);
    if (!trust.valid()) return {{}, trust.error};
    const auto verified = verify_release_manifest(signedManifest.value->manifestText,
                                                  signedManifest.value->signature, *trust.value, "current");
    if (!verified.valid()) return {{}, verified.error};
    const auto &manifest = verified.value->manifest();
    if (manifest.channel != channel)
      return {{}, fail(ErrorCode::channel_mismatch, "signed release channel differs from requested channel")};

    const ReleaseComponent *selected = nullptr;
    for (const auto &component : manifest.components)
    {
      if (component.kind != ComponentKind::target_sdk || !component.target || *component.target != target)
        continue;
      if (selected)
        return {{}, fail(ErrorCode::malformed_manifest, "release contains multiple target SDK components for the requested target")};
      selected = &component;
    }
    if (!selected)
      return {{}, fail(ErrorCode::unsupported_host_artifact, "release has no target SDK component for the requested target")};

    const auto version = version_string(manifest.version);
    if (selected->installPath && *selected->installPath != "target-sdks")
      return {{}, fail(ErrorCode::unsupported_components, "target SDK installation is restricted to the owned target-sdks root")};
    const fs::path namespacePath{"target-sdks"};

    std::error_code ec;
    const auto componentRootStatus = fs::symlink_status(componentRoot, ec);
    if (!ec && fs::is_symlink(componentRootStatus))
      return {{}, fail(ErrorCode::staging_failed, "target SDK component root must not be a symlink")};
    if (ec != std::errc::no_such_file_or_directory && ec)
      return {{}, fail(ErrorCode::staging_failed, "target SDK component root could not be inspected")};
    ec.clear();
    fs::path checked = componentRoot;
    for (const auto &part : namespacePath / target.triple)
    {
      checked /= part;
      const auto status = fs::symlink_status(checked, ec);
      if (!ec && fs::is_symlink(status))
        return {{}, fail(ErrorCode::staging_failed, "target SDK component path contains a symlink")};
      if (ec != std::errc::no_such_file_or_directory && ec)
        return {{}, fail(ErrorCode::staging_failed, "target SDK component path could not be inspected")};
      ec.clear();
    }
    const fs::path targetRoot = componentRoot / namespacePath / target.triple;
    const fs::path destination = targetRoot / version;
    const auto destinationStatus = fs::symlink_status(destination, ec);
    if (!ec && fs::is_symlink(destinationStatus))
      return {{}, fail(ErrorCode::staging_failed, "target SDK destination must not be a symlink")};
    if (!ec && fs::exists(destinationStatus))
    {
      const auto receiptPath = destination / "share" / "vix" / "target-sdk-install.toml";
      std::ifstream receiptInput(receiptPath, std::ios::binary);
      const std::string receiptText{std::istreambuf_iterator<char>{receiptInput}, std::istreambuf_iterator<char>{}};
      const auto expected = std::string{"format = 1\nversion = \""} + version + "\"\ntarget = \"" +
                            target.triple + "\"\ncomponent = \"" + selected->id + "\"\ndigest = \"" +
                            selected->digest.value + "\"\n";
      if (receiptInput.is_open() && receiptText == expected)
        return {TargetSdkInstallOutcome{selected->id, target, destination, true}, {}};
      return {{}, fail(ErrorCode::already_installed, "a different target SDK already occupies this versioned path")};
    }
    if (ec != std::errc::no_such_file_or_directory && ec)
      return {{}, fail(ErrorCode::staging_failed, "target SDK destination could not be inspected")};
    ec.clear();
    fs::create_directories(targetRoot, ec);
    if (ec || fs::is_symlink(fs::symlink_status(targetRoot, ec)) || ec)
      return {{}, fail(ErrorCode::staging_failed, "target SDK installation root is invalid or symlinked")};

    static std::atomic<std::uint64_t> stagingSequence{0};
    const auto staging = targetRoot / (".staging-" + version + "-" +
                                       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
                                       std::to_string(stagingSequence.fetch_add(1, std::memory_order_relaxed)));
    if (!fs::create_directory(staging, ec) || ec)
      return {{}, fail(ErrorCode::staging_failed, "unique target SDK staging directory could not be created")};
    const auto cleanup = [&]
    {
      (void)detail::retire_owned_installation_tree(staging);
    };
    const auto archive = fetcher_.fetch(selected->location, staging / "component.archive");
    if (!archive.valid()) { cleanup(); return {{}, archive.error}; }
    const auto archiveSize = fs::file_size(*archive.value, ec);
    if (ec || archiveSize > maximum_distribution_archive_bytes ||
        (selected->size && archiveSize != *selected->size))
    {
      cleanup();
      return {{}, fail(ErrorCode::artifact_digest_mismatch, "target SDK archive size differs from signed metadata or exceeds the bound")};
    }
    const auto input = detail::read_archive_input(*archive.value, archiveSize);
    if (!input.valid()) { cleanup(); return {{}, input.error}; }
    const auto &bytes = *input.value;
    if (bytes.size() != archiveSize || !verify_distribution_artifact(bytes, selected->digest).valid())
    {
      cleanup();
      return {{}, fail(ErrorCode::artifact_digest_mismatch, "target SDK archive differs from signed digest")};
    }
    const auto extracted = extractor_.extract_verified_bytes(selected->archive, bytes, staging / "unpacked");
    if (!extracted.valid()) { cleanup(); return {{}, extracted.error}; }
    if (!fs::is_directory(*extracted.value / "include", ec) || ec ||
        !fs::is_regular_file(*extracted.value / "lib" / "cmake" / "Vix" / "VixConfig.cmake", ec) || ec)
    {
      cleanup();
      return {{}, fail(ErrorCode::invalid_distribution, "target SDK is missing public headers or its Vix CMake package")};
    }
    const auto metadataDirectory = *extracted.value / "share" / "vix";
    const auto metadataStatus = fs::symlink_status(metadataDirectory, ec);
    if (ec || !fs::is_directory(metadataStatus) || fs::is_symlink(metadataStatus))
    {
      cleanup();
      return {{}, fail(ErrorCode::invalid_distribution, "target SDK metadata directory must be a real directory")};
    }
    const auto receiptPath = metadataDirectory / "target-sdk-install.toml";
    (void)fs::symlink_status(receiptPath, ec);
    if (!ec || (ec != std::errc::no_such_file_or_directory && ec))
    {
      cleanup();
      return {{}, fail(ErrorCode::invalid_distribution, "target SDK archive contains a conflicting ownership record")};
    }
    ec.clear();
    std::ofstream receiptOutput(receiptPath,
                                std::ios::binary | std::ios::trunc);
    receiptOutput << "format = 1\nversion = \"" << version << "\"\ntarget = \"" << target.triple
                  << "\"\ncomponent = \"" << selected->id << "\"\ndigest = \""
                  << selected->digest.value << "\"\n";
    receiptOutput.close();
    if (!receiptOutput) { cleanup(); return {{}, fail(ErrorCode::staging_failed, "target SDK ownership metadata could not be written")}; }
    fs::rename(*extracted.value, destination, ec);
    if (ec) { cleanup(); return {{}, fail(ErrorCode::staging_failed, "validated target SDK could not be atomically promoted")}; }
    cleanup();
    return {TargetSdkInstallOutcome{selected->id, target, destination, false}, {}};
  }
} // namespace vix::cli::distribution
