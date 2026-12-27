#include <vix/cli/diagnostics/SanitizerEvidence.hpp>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <string_view>
#include <system_error>

#ifndef _WIN32
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <vector>
#endif

namespace vix::cli::diagnostics
{
  SanitizerReportDestination::SanitizerReportDestination(
      const std::filesystem::path &privateParent)
  {
#ifdef _WIN32
    (void)privateParent;
    error_ = "private sanitizer report directories need native Windows ACL qualification";
#else
    std::error_code pathError;
    const auto absoluteParent = std::filesystem::absolute(privateParent, pathError);
    if (pathError)
    { error_ = "sanitizer report parent cannot be resolved"; return; }
    const auto pattern = (absoluteParent / "vix-sanitizer-XXXXXX").string();
    if (pattern.find(':') != std::string::npos)
    { error_ = "sanitizer report path contains an option separator"; return; }
    std::vector<char> mutablePattern(pattern.begin(), pattern.end());
    mutablePattern.push_back('\0');
    char *createdPath = ::mkdtemp(mutablePattern.data());
    if (!createdPath)
    { error_ = std::strerror(errno); return; }
    directory_ = createdPath;
    struct stat info{};
    if (::lstat(directory_.c_str(), &info) != 0 || !S_ISDIR(info.st_mode) ||
        info.st_uid != ::getuid() || (info.st_mode & 077) != 0)
    {
      error_ = "sanitizer destination is not owner-private";
      std::error_code ignored;
      std::filesystem::remove_all(directory_, ignored);
      directory_.clear();
    }
    else
    {
#ifdef __APPLE__
      createdSeconds_ = static_cast<long long>(info.st_mtimespec.tv_sec);
      createdNanoseconds_ = static_cast<long long>(info.st_mtimespec.tv_nsec);
#else
      createdSeconds_ = static_cast<long long>(info.st_mtim.tv_sec);
      createdNanoseconds_ = static_cast<long long>(info.st_mtim.tv_nsec);
#endif
    }
#endif
  }

  SanitizerReportDestination::~SanitizerReportDestination()
  {
    if (!directory_.empty())
    {
      std::error_code ignored;
      std::filesystem::remove_all(directory_, ignored);
    }
  }

  ReportInspection SanitizerReportDestination::inspect(unsigned long long childPid,
      SanitizerKind kind, std::size_t maxBytes, std::size_t maxFindings,
      std::string_view artifactPrefix) const
  {
    ReportInspection result;
#ifdef _WIN32
    (void)childPid; (void)kind; (void)maxBytes; (void)maxFindings; (void)artifactPrefix;
    result.status = ReportStatus::unsupported;
    return result;
#else
    if (directory_.empty() || childPid == 0)
    { result.status = ReportStatus::unsafe_artifact; return result; }
    const int directoryFd = ::open(directory_.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (directoryFd < 0)
    { result.status = ReportStatus::io_failure; return result; }
    struct stat dirInfo{};
    if (::fstat(directoryFd, &dirInfo) != 0 || !S_ISDIR(dirInfo.st_mode) ||
        dirInfo.st_uid != ::getuid() || (dirInfo.st_mode & 077) != 0)
    {
      ::close(directoryFd);
      result.status = ReportStatus::unsafe_artifact;
      return result;
    }
    if (artifactPrefix != "report" && artifactPrefix != "ubsan")
    { ::close(directoryFd); result.status = ReportStatus::unsafe_artifact; return result; }
    const std::string prefix = std::string(artifactPrefix) + ".";
    const std::string expected = prefix + std::to_string(childPid);
    const int scanFd = ::dup(directoryFd);
    DIR *listing = scanFd >= 0 ? ::fdopendir(scanFd) : nullptr;
    if (!listing)
    {
      if (scanFd >= 0) ::close(scanFd);
      ::close(directoryFd);
      result.status = ReportStatus::io_failure;
      return result;
    }
    bool seen = false;
    bool mismatch = false;
    errno = 0;
    while (const auto *entry = ::readdir(listing))
    {
      const std::string_view name(entry->d_name);
      if (name == expected) seen = true;
      else if (name.rfind(prefix, 0) == 0) mismatch = true;
    }
    const int scanError = errno;
    ::closedir(listing);
    if (scanError)
    {
      ::close(directoryFd);
      result.status = ReportStatus::io_failure;
      return result;
    }
    if (mismatch || !seen)
    {
      ::close(directoryFd);
      result.status = mismatch ? ReportStatus::mismatched : ReportStatus::missing;
      return result;
    }
    const int fileFd = ::openat(directoryFd, expected.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    ::close(directoryFd);
    if (fileFd < 0)
    { result.status = ReportStatus::unsafe_artifact; return result; }
    struct stat info{};
    if (::fstat(fileFd, &info) != 0 || !S_ISREG(info.st_mode) ||
        info.st_uid != ::getuid() || (info.st_mode & 0007) != 0 || info.st_size < 0)
    {
      ::close(fileFd);
      result.status = ReportStatus::unsafe_artifact;
      return result;
    }
#ifdef __APPLE__
    const auto modified = info.st_mtimespec;
#else
    const auto modified = info.st_mtim;
#endif
    if (static_cast<long long>(modified.tv_sec) < createdSeconds_ ||
        (static_cast<long long>(modified.tv_sec) == createdSeconds_ &&
         static_cast<long long>(modified.tv_nsec) < createdNanoseconds_))
    {
      ::close(fileFd);
      result.status = ReportStatus::stale;
      return result;
    }
    const std::size_t limit = std::min(maxBytes, static_cast<std::size_t>(16 * 1024 * 1024));
    if (static_cast<unsigned long long>(info.st_size) > limit)
    {
      ::close(fileFd);
      result.status = ReportStatus::oversized;
      return result;
    }
    result.evidence.resize(static_cast<std::size_t>(info.st_size));
    std::size_t offset = 0;
    while (offset < result.evidence.size())
    {
      const ssize_t count = ::read(fileFd, result.evidence.data() + offset,
                                   result.evidence.size() - offset);
      if (count < 0 && errno == EINTR) continue;
      if (count <= 0)
      {
        ::close(fileFd);
        result.evidence.clear();
        result.status = ReportStatus::io_failure;
        return result;
      }
      offset += static_cast<std::size_t>(count);
    }
    struct stat after{};
    if (::fstat(fileFd, &after) != 0 || after.st_size != info.st_size ||
#ifdef __APPLE__
        after.st_mtimespec.tv_sec != info.st_mtimespec.tv_sec ||
        after.st_mtimespec.tv_nsec != info.st_mtimespec.tv_nsec)
#else
        after.st_mtim.tv_sec != info.st_mtim.tv_sec ||
        after.st_mtim.tv_nsec != info.st_mtim.tv_nsec)
#endif
    {
      ::close(fileFd);
      result.evidence.clear();
      result.status = ReportStatus::io_failure;
      return result;
    }
    ::close(fileFd);
    const std::string_view marker = kind == SanitizerKind::address ?
      "ERROR: AddressSanitizer:" : kind == SanitizerKind::thread ?
      "WARNING: ThreadSanitizer:" : "runtime error:";
    constexpr std::string_view leakMarker = "ERROR: LeakSanitizer:";
    maxFindings = std::min(maxFindings, static_cast<std::size_t>(64));
    std::size_t position = 0;
    while (position < result.evidence.size())
    {
      const auto primary = result.evidence.find(marker, position);
      const auto leak = kind == SanitizerKind::address ?
        result.evidence.find(leakMarker, position) : std::string::npos;
      position = std::min(primary, leak);
      if (position == std::string::npos) break;
      if (result.findings.size() >= maxFindings)
      { result.complete = false; break; }
      const auto end = result.evidence.find('\n', position);
      result.findings.push_back({position, end == std::string::npos ?
        result.evidence.size() - position : end - position});
      position += position == leak ? leakMarker.size() : marker.size();
    }
    result.status = result.findings.empty() ? ReportStatus::malformed : ReportStatus::corroborated;
    return result;
#endif
  }
} // namespace vix::cli::diagnostics
