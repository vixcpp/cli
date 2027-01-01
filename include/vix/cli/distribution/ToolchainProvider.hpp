#ifndef VIX_CLI_DISTRIBUTION_TOOLCHAIN_PROVIDER_HPP
#define VIX_CLI_DISTRIBUTION_TOOLCHAIN_PROVIDER_HPP
#include <vix/cli/distribution/Distribution.hpp>
#include <vix/engine/NativeToolchainEnvironment.hpp>

namespace vix::cli::distribution
{
  // The platform SDK is the host OS development SDK, never the Vix SDK.
  enum class DevelopmentComponent { c_compiler, cxx_compiler, archiver, platform_sdk,
    c_standard_library, cxx_standard_library };
  enum class LinuxPackageFamily { debian, fedora, arch, suse };
  // Bounded data-only interpretation of the OS supplier's ID/ID_LIKE fields.
  // Unknown/ambiguous families are rejected; no shell or provider is executed.
  [[nodiscard]] Result<LinuxPackageFamily> parse_linux_package_family(std::string_view osRelease);
  // Observe only the platform's standard os-release files on a Linux host.
  [[nodiscard]] Result<LinuxPackageFamily> observe_linux_package_family();

  struct ToolchainProviderRequest
  {
    HostPlatform host;
    // Observed missing components, never inferred from arbitrary error text.
    // A frontend must preserve explicit tool selections before making a plan.
    std::vector<DevelopmentComponent> missing;
    std::optional<LinuxPackageFamily> linuxFamily;
    std::filesystem::path workingDirectory;
    std::optional<vix::engine::native::NativeToolchainEnvironment> environment;
  };
  struct ToolchainProviderPlan
  {
    std::string catalog{"vix.native-toolchain-providers.v1"};
    std::string provider;
    HostPlatform host;
    std::vector<DevelopmentComponent> components;
    vix::engine::process::Command command;
    bool requiresPrivileges{false};
    bool vendorInteraction{false};
  };
  // Data-only preparation through the existing executable resolver. Never
  // executes a provider, changes the environment, grants approval, downloads
  // tools or certifies readiness. Provider licences, permissions and transaction
  // behavior remain the vendor's responsibility. No foreign SDK is requested.
  [[nodiscard]] Result<ToolchainProviderPlan> plan_toolchain_provider(const ToolchainProviderRequest &request);

  enum class ToolchainProviderPermission { denied, approved, approved_with_elevation };
  // Revalidate the catalogue plan before invoking the native-host provider.
  // Linux elevation, when approved, uses noninteractive sudo and never reads a
  // password. Vendor UI and external package transactions remain vendor-owned;
  // interruption cannot promise their rollback. A returned observation is
  // process evidence only: even exit zero requires a fresh readiness probe.
  [[nodiscard]] Result<vix::engine::process::Observation> execute_toolchain_provider(
      const ToolchainProviderPlan &plan, ToolchainProviderPermission permission,
      vix::engine::process::ObservationOptions options = {});
}
#endif
