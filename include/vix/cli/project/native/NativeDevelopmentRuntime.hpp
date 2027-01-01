/** @file NativeDevelopmentRuntime.hpp
 *  Native build/run/test orchestration over the current lock and package graph.
 */
#ifndef VIX_CLI_PROJECT_NATIVE_NATIVE_DEVELOPMENT_RUNTIME_HPP
#define VIX_CLI_PROJECT_NATIVE_NATIVE_DEVELOPMENT_RUNTIME_HPP

#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <vix/cli/project/native/AcquisitionMode.hpp>
#include <vix/cli/project/ProjectError.hpp>
#include <vix/cli/project/ProjectSnapshot.hpp>
#include <vix/cli/project/native/PackageBuildGraph.hpp>
#include <vix/cli/project/native/Lockfile.hpp>
#include <vix/cli/project/native/Models.hpp>
#include <vix/engine/SanitizerMode.hpp>
#include <vix/engine/Event.hpp>
#include <vix/engine/NativeBuildPlanner.hpp>

namespace vix::cli::project::native
{
  enum class NativeDevelopmentErrorCode
  {
    none,
    project_error,
    missing_lock,
    stale_lock,
    invalid_lock,
    package_preparation_failure,
    target_not_found,
    target_ambiguous,
    target_not_buildable,
    target_not_runnable,
    artifact_unavailable,
    test_not_found,
    invalid_test_registration,
    build_failure,
    process_execution_failure
  };

  struct NativeTestObservation
  {
    std::string name;
    int exitCode{0};
    int terminatingSignal{0};
    unsigned long long processId{0};
    bool started{false};
    bool evidenceComplete{true};
    bool captureComplete{true};
    std::string stdoutEvidence;
    std::string stderrEvidence;
    std::string errorMessage;
    bool timedOut{false};
    int expectedExitCode{0};
    // Compile checks retain the actual compiler status. Acceptance also
    // requires the Engine-validated acceptance policy, beyond the exit code.
    bool compileCheck{false};
    bool acceptedCompileCheck{false};
    std::string compileCheckFailure;
    vix::engine::native::NativeTestKind compileCheckKind{vix::engine::native::NativeTestKind::compile_fail};
    bool skipped{false}; // Declared normal skip status, never a passed test.
  };

  struct NativeDevelopmentResult
  {
    int exitCode{1};
    // Owned effective child environment, supplied by the common Engine resolver.
    std::optional<vix::engine::native::NativeToolchainEnvironment> environment{};
    std::string diagnostic{};
    std::string output{};
    NativeDevelopmentErrorCode code{NativeDevelopmentErrorCode::project_error};
    std::optional<project::ProjectError> projectError{};
    std::optional<std::filesystem::path> artifactPath{};
    std::vector<vix::engine::native::NativePlannedArtifact> artifacts{};
    // Set only when the private native plan verified that no build tasks ran.
    std::optional<std::string> upToDateTarget{};
    std::string testProjectName{};
    std::vector<NativeTestObservation> testObservations{};
    std::string compatibilityReason{};
    // Native CMake builds retain stdout and stderr independently. The complete
    // backend streams are stored in the generated build directory.
    std::string stderrOutput{};
    bool captureComplete{true};
    unsigned long long runtimeProcessId{0};
    int terminatingSignal{0};
    bool cancelled{false}; // Engine observed an interrupted build operation.
    std::string
        buildConfiguration{};     // Authoritative native context metadata for artifact consumers.
    bool runtimePresented{false}; // command-owned runner forwarded streams/status
    std::vector<vix::engine::native::NativeEmittedArtifact> emittedArtifacts{};
    std::vector<std::string> platformExcludedTests{}; // Declarations not executed; no fabricated process observation.
    [[nodiscard]] bool success() const noexcept { return exitCode == 0; }
  };

  struct NativeDevelopmentCallbackResult
  {
    bool success{false};
    int exitCode{1};
    std::optional<project::ProjectSnapshot> snapshot;
    std::string diagnostic;
    std::string output;
  };

  // Optional seams for focused runtime tests and embedders. Empty callbacks
  // retain the production CMake/process/P10Q implementation.
  struct NativeDevelopmentHooks
  {
    // Structured Engine lifecycle events stay separate from application output.
    std::function<void(const vix::engine::Event &)> engineEvent;
    std::function<void(std::size_t)> planReady;
    std::function<void(std::size_t)> testPlanReady;
    std::function<void(std::size_t)> transferBytes;
    std::function<void(std::string_view)> buildConfiguration;
    bool showInternalTaskIdentities{false};
    // Optional command-owned cancellation for observed test execution.
    std::atomic<bool> *stopRequested{nullptr};
    // Command boundary supplies the existing interactive owned-child runner.
    // Build orchestration stays independent of terminal and diagnostic policy.
    std::function<NativeDevelopmentResult(
        const std::vector<std::string> &, const std::filesystem::path &,
        vix::engine::SanitizerMode)> launch;
    std::function<std::optional<std::vector<MaterializedLockedPackage>>(
        const std::filesystem::path &, const NativeProject &, const Lockfile &, AcquisitionMode, std::string &)> preparePackages;
    std::function<NativeDevelopmentCallbackResult(
        const std::filesystem::path &, const std::filesystem::path &, const std::filesystem::path &,
        const NativeProject &, const Lockfile &, const std::vector<MaterializedLockedPackage> &, std::string_view,
        vix::engine::SanitizerMode)> configure;
    std::function<NativeDevelopmentCallbackResult(
        const std::filesystem::path &, const std::filesystem::path &, const project::ProjectSnapshot &,
        const std::optional<std::string> &, int, vix::engine::SanitizerMode)> build;
    std::function<NativeDevelopmentCallbackResult(
        const std::vector<std::string> &, const std::filesystem::path &,
        vix::engine::SanitizerMode)> execute;
    // Opt-in CLI management supervision; existing Run/Test cancellation owners
    // retain their current policy unless explicitly requested.
    bool forwardInterrupts{false};
    // Test execution with child-only environment overrides. If present this
    // supersedes the legacy argv-only test hook; it must honor command data.
    std::function<NativeDevelopmentCallbackResult(
        const vix::engine::process::Command &, vix::engine::SanitizerMode)> executeCommand;
    // Owned interactive launch retaining the child runtime environment. This
    // supersedes launch when supplied; no callback is invoked under a lock.
    std::function<NativeDevelopmentResult(
        const vix::engine::process::Command &, vix::engine::SanitizerMode)> launchCommand;
  };

  [[nodiscard]] NativeDevelopmentResult build_native_project(
    const std::filesystem::path &projectRoot,
    const std::optional<std::string> &target = std::nullopt,
    int jobs = 0,
    std::string_view preset = "dev",
    AcquisitionMode mode = AcquisitionMode::online,
    const NativeDevelopmentHooks *hooks = nullptr,
    vix::engine::SanitizerMode diagnosticMode = vix::engine::SanitizerMode::None,
    bool clean = false,
    const vix::engine::native::NativeBuildControls *controls = nullptr,
    std::string_view targetTriple = {},
    const std::filesystem::path &sysroot = {});

  [[nodiscard]] NativeDevelopmentResult run_native_project(
    const std::filesystem::path &projectRoot,
    const std::optional<std::string> &target,
    const std::vector<std::string> &arguments = {},
    std::string_view preset = "dev",
    AcquisitionMode mode = AcquisitionMode::online,
    const NativeDevelopmentHooks *hooks = nullptr,
    vix::engine::SanitizerMode diagnosticMode = vix::engine::SanitizerMode::None,
    const std::filesystem::path &runtimeWorkingDirectory = {});

  [[nodiscard]] NativeDevelopmentResult build_native_runnable_project(
    const std::filesystem::path &projectRoot,
    const std::optional<std::string> &target = std::nullopt,
    std::string_view preset = "dev",
    AcquisitionMode mode = AcquisitionMode::online,
    const NativeDevelopmentHooks *hooks = nullptr,
    vix::engine::SanitizerMode diagnosticMode = vix::engine::SanitizerMode::None);

  [[nodiscard]] NativeDevelopmentResult test_native_project(
    const std::filesystem::path &projectRoot,
    const std::optional<std::string> &testName = std::nullopt,
    bool listOnly = false,
    const std::vector<std::string> &ctestArguments = {},
    std::string_view testPattern = {},
    std::string_view preset = "dev",
    AcquisitionMode mode = AcquisitionMode::online,
    const NativeDevelopmentHooks *hooks = nullptr,
    vix::engine::SanitizerMode diagnosticMode = vix::engine::SanitizerMode::None,
    bool failFast = false,
    int parallelJobs = 0,
    std::string_view targetTriple = {},
    const std::filesystem::path &sysroot = {});
} // namespace vix::cli::project::native

#endif
