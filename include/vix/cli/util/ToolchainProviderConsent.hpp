#ifndef VIX_CLI_UTIL_TOOLCHAIN_PROVIDER_CONSENT_HPP
#define VIX_CLI_UTIL_TOOLCHAIN_PROVIDER_CONSENT_HPP
#include <vix/cli/distribution/ToolchainProvider.hpp>
#include <array>
#include <istream>
#include <ostream>

namespace vix::cli::util
{
  // Frontend presentation only. A noninteractive caller never grants approval.
  // The provider executor independently revalidates the approved catalogue.
  inline distribution::ToolchainProviderPermission request_toolchain_provider_consent(
      const distribution::ToolchainProviderPlan &plan, std::istream &input,
      std::ostream &output, bool interactive)
  {
    using Permission = distribution::ToolchainProviderPermission;
    if (!interactive || plan.catalog != "vix.native-toolchain-providers.v1") return Permission::denied;
    const char *label = nullptr;
    if (plan.provider == "linux.apt") label = "APT";
    else if (plan.provider == "linux.dnf") label = "DNF";
    else if (plan.provider == "linux.pacman") label = "Pacman";
    else if (plan.provider == "linux.zypper") label = "Zypper";
    else if (plan.provider == "windows.microsoft-build-tools") label = "Microsoft Build Tools";
    else if (plan.provider == "macos.apple-command-line-tools") label = "Apple Command Line Tools";
    if (!label) return Permission::denied;
    const auto approve = [&] {
      std::array<char, 32> answer{};
      output << " [y/N] " << std::flush;
      if (!input.getline(answer.data(), static_cast<std::streamsize>(answer.size()))) return false;
      std::string_view value{answer.data()};
      const auto first = value.find_first_not_of(" \t\r");
      if (first == std::string_view::npos) return false;
      value = value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
      return value == "y" || value == "Y" || value == "yes" || value == "YES";
    };
    if (plan.components.empty() || plan.components.size() > 16) return Permission::denied;
    for (const auto component : plan.components)
    {
      switch (component)
      {
      case distribution::DevelopmentComponent::c_compiler:
      case distribution::DevelopmentComponent::cxx_compiler:
      case distribution::DevelopmentComponent::archiver:
      case distribution::DevelopmentComponent::platform_sdk:
      case distribution::DevelopmentComponent::c_standard_library:
      case distribution::DevelopmentComponent::cxx_standard_library: break;
      default: return Permission::denied;
      }
    }
    output << "Vix can ask " << label << " to install the missing native development components.\n"
           << "Required:";
    for (const auto component : plan.components)
      output << ' ' << (component == distribution::DevelopmentComponent::c_compiler ? "C-compiler" :
          component == distribution::DevelopmentComponent::cxx_compiler ? "C++-compiler" :
          component == distribution::DevelopmentComponent::archiver ? "archiver" :
          component == distribution::DevelopmentComponent::platform_sdk ? "OS-SDK" :
          component == distribution::DevelopmentComponent::c_standard_library ? "C-standard-library" : "C++-standard-library");
    output << "\nThe provider controls downloads, licences and its own installation transaction.\n"
           << "Install through this provider now?";
    if (!approve()) return Permission::denied;
    if (plan.requiresPrivileges)
    {
      output << "Also authorize the provider's administrator privileges?";
      if (!approve()) return Permission::denied;
      return Permission::approved_with_elevation;
    }
    return Permission::approved;
  }
}
#endif
