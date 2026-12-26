#ifndef VIX_CLI_PROJECT_NATIVE_PACKAGE_VERIFICATION_METRICS_HPP
#define VIX_CLI_PROJECT_NATIVE_PACKAGE_VERIFICATION_METRICS_HPP

#ifdef VIX_P10P_METRICS
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <set>
#include <string>

namespace vix::cli::project::native::detail
{
  struct PackageVerificationMetrics
  {
    std::atomic<std::uint64_t> inspectRequests{0};
    std::atomic<std::uint64_t> canonicalReads{0};
    std::atomic<std::uint64_t> canonicalBytes{0};
    std::atomic<std::uint64_t> digestComputations{0};
    std::atomic<std::uint64_t> packageObjectDigests{0};
    std::atomic<std::uint64_t> nodeIdentityDigests{0};
    std::atomic<std::uint64_t> rootRequirementDigests{0};
    std::atomic<std::uint64_t> parseCalls{0};
    std::atomic<std::uint64_t> canonicalizationCalls{0};
    std::atomic<std::uint64_t> verifiedReuses{0};
    std::atomic<std::uint64_t> materializationChecks{0};
    std::atomic<std::uint64_t> materializationWrites{0};
    std::atomic<std::uint64_t> sourceAcquisitions{0};
    std::atomic<std::uint64_t> inspectNs{0};
    std::atomic<std::uint64_t> readNs{0};
    std::atomic<std::uint64_t> hashNs{0};
    std::atomic<std::uint64_t> parseNs{0};
    std::atomic<std::uint64_t> canonicalizationNs{0};
    std::atomic<std::uint64_t> acquisitionNs{0};
    std::atomic<std::uint64_t> materializationNs{0};
    std::atomic<std::uint64_t> manifestLockNs{0};
    std::atomic<std::uint64_t> planNs{0};
    std::mutex objectsMutex;
    std::set<std::string> objects;

    void observe(const std::string &digest)
    {
      std::lock_guard lock{objectsMutex};
      objects.insert(digest);
    }

    ~PackageVerificationMetrics()
    {
      std::fprintf(stderr,
        "P10P_METRICS unique_content_objects=%zu inspect_requests=%llu canonical_object_reads=%llu "
        "canonical_bytes_read=%llu digest_computations=%llu package_object_digests=%llu "
        "node_identity_digests=%llu root_requirement_digests=%llu canonical_parse_calls=%llu "
        "canonicalization_calls=%llu verified_content_reuses=%llu materialization_checks=%llu "
        "materialization_writes=%llu source_acquisitions=%llu inspect_ns=%llu read_ns=%llu "
        "hash_ns=%llu parse_ns=%llu canonicalization_ns=%llu acquisition_ns=%llu materialization_ns=%llu "
        "manifest_lock_ns=%llu plan_ns=%llu\n",
        objects.size(),
        static_cast<unsigned long long>(inspectRequests.load()),
        static_cast<unsigned long long>(canonicalReads.load()),
        static_cast<unsigned long long>(canonicalBytes.load()),
        static_cast<unsigned long long>(digestComputations.load()),
        static_cast<unsigned long long>(packageObjectDigests.load()),
        static_cast<unsigned long long>(nodeIdentityDigests.load()),
        static_cast<unsigned long long>(rootRequirementDigests.load()),
        static_cast<unsigned long long>(parseCalls.load()),
        static_cast<unsigned long long>(canonicalizationCalls.load()),
        static_cast<unsigned long long>(verifiedReuses.load()),
        static_cast<unsigned long long>(materializationChecks.load()),
        static_cast<unsigned long long>(materializationWrites.load()),
        static_cast<unsigned long long>(sourceAcquisitions.load()),
        static_cast<unsigned long long>(inspectNs.load()),
        static_cast<unsigned long long>(readNs.load()),
        static_cast<unsigned long long>(hashNs.load()),
        static_cast<unsigned long long>(parseNs.load()),
        static_cast<unsigned long long>(canonicalizationNs.load()),
        static_cast<unsigned long long>(acquisitionNs.load()),
        static_cast<unsigned long long>(materializationNs.load()),
        static_cast<unsigned long long>(manifestLockNs.load()),
        static_cast<unsigned long long>(planNs.load()));
    }
  };

  inline PackageVerificationMetrics &package_metrics()
  {
    static PackageVerificationMetrics metrics;
    return metrics;
  }

  class PackageMetricTimer
  {
  public:
    explicit PackageMetricTimer(std::atomic<std::uint64_t> &counter)
      : counter_(counter), started_(std::chrono::steady_clock::now()) {}
    ~PackageMetricTimer()
    {
      counter_.fetch_add(static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - started_).count()), std::memory_order_relaxed);
    }
  private:
    std::atomic<std::uint64_t> &counter_;
    std::chrono::steady_clock::time_point started_;
  };
}

#define VIX_P10P_COUNT(field) ::vix::cli::project::native::detail::package_metrics().field.fetch_add(1, std::memory_order_relaxed)
#define VIX_P10P_ADD(field, value) ::vix::cli::project::native::detail::package_metrics().field.fetch_add((value), std::memory_order_relaxed)
#define VIX_P10P_JOIN_PARTS(left, right) left##right
#define VIX_P10P_JOIN(left, right) VIX_P10P_JOIN_PARTS(left, right)
#define VIX_P10P_TIMER(field) ::vix::cli::project::native::detail::PackageMetricTimer VIX_P10P_JOIN(p10pTimer, __LINE__){::vix::cli::project::native::detail::package_metrics().field}
#define VIX_P10P_OBJECT(value) ::vix::cli::project::native::detail::package_metrics().observe(value)
#else
#define VIX_P10P_COUNT(field) ((void)0)
#define VIX_P10P_ADD(field, value) ((void)0)
#define VIX_P10P_TIMER(field) ((void)0)
#define VIX_P10P_OBJECT(value) ((void)0)
#endif

#endif
