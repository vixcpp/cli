#ifndef VIX_CLI_DISTRIBUTION_DEVELOPMENT_READINESS_HPP
#define VIX_CLI_DISTRIBUTION_DEVELOPMENT_READINESS_HPP

#include <vix/engine/NativeBuild.hpp>
#include <vix/engine/Process.hpp>

namespace vix::cli::distribution
{
  enum class DevelopmentComponent;
  struct DevelopmentReadinessRequest
  {
    // Existing caller-owned directory. Each call atomically claims and retires
    // its own child; existing projects, caches and sibling probes are untouched.
    std::filesystem::path scratchParent;
    std::string compiler;
    std::string cCompiler;
    std::optional<vix::engine::native::NativeToolchainEnvironment> environment;
    // Resolved and verified by the existing SDK provider, never acquired here.
    // Absence permits a toolchain probe but cannot establish SDK readiness.
    std::optional<vix::engine::native::NativeSdkUsage> sdk;
    std::vector<vix::engine::native::NativeConfigurationInput> configurationInputs;
    const std::atomic<bool> *stopRequested{nullptr};
    // Opt-in single-owner process signal handling, following Engine's policy.
    bool forwardInterrupts{false};
  };

  struct DevelopmentReadiness
  {
    bool compiledCAndCxx{false};
    bool archived{false};
    bool linked{false};
    bool executed{false};
    bool sdkVerified{false};
    // The foundational public API actually compiled/linked by this probe;
    // this is not exhaustive SDK API or C++ ABI qualification.
    std::vector<std::string> sdkComponents;
    bool cancelled{false};
    // Positive tool-lookup evidence only, not an inferred cause of every
    // failed build. An unavailable explicit locator must not be substituted.
    std::vector<DevelopmentComponent> unavailableTools;
    bool explicitSelectionUnavailable{false};
    std::string issue;
    vix::engine::native::NativeToolchainIdentity toolchain;
    vix::engine::ExecutionResult build;
    vix::engine::process::Observation run;
    [[nodiscard]] bool ready() const noexcept
    { return compiledCAndCxx && archived && linked && executed && sdkVerified && issue.empty(); }
  };

  // Explicit installation/environment validation, never invoked by an ordinary
  // build. Uses Engine's native model, tool resolution, scheduler and processes.
  // No downloads, provider installation, terminal output or persistent readiness
  // certification. Calls may run concurrently with independent owned stages.
  [[nodiscard]] DevelopmentReadiness inspect_development_readiness(const DevelopmentReadinessRequest &request);
}
#endif
