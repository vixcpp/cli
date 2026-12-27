#ifndef VIX_CLI_INTERNAL_SANITIZER_EVIDENCE_HPP
#define VIX_CLI_INTERNAL_SANITIZER_EVIDENCE_HPP

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace vix::cli::diagnostics
{
  enum class SanitizerKind { address, undefined, thread };
  enum class ReportStatus
  {
    corroborated, missing, mismatched, stale, malformed, oversized,
    unsafe_artifact, io_failure, unsupported
  };

  struct ReportSpan
  {
    std::size_t offset{0};
    std::size_t length{0};
  };

  struct ReportInspection
  {
    ReportStatus status{ReportStatus::missing};
    std::string evidence; // one bounded copy, never repeated in each finding
    std::vector<ReportSpan> findings;
    bool complete{true};
  };

  class SanitizerReportDestination
  {
  public:
    explicit SanitizerReportDestination(const std::filesystem::path &privateParent);
    ~SanitizerReportDestination();
    SanitizerReportDestination(const SanitizerReportDestination &) = delete;
    SanitizerReportDestination &operator=(const SanitizerReportDestination &) = delete;
    [[nodiscard]] bool available() const noexcept { return !directory_.empty(); }
    [[nodiscard]] const std::string &error() const noexcept { return error_; }
    [[nodiscard]] std::filesystem::path log_prefix() const { return directory_ / "report"; }
    [[nodiscard]] ReportInspection inspect(unsigned long long childPid,
      SanitizerKind kind, std::size_t maxBytes = 16 * 1024 * 1024,
      std::size_t maxFindings = 64,
      std::string_view artifactPrefix = "report") const;

  private:
    std::filesystem::path directory_;
    std::string error_;
    long long createdSeconds_{0};
    long long createdNanoseconds_{0};
  };
} // namespace vix::cli::diagnostics

#endif
