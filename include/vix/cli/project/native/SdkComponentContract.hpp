/** @file SdkComponentContract.hpp
 *  Public manifest spelling and installed CMake export identity.
 */
#ifndef VIX_CLI_PROJECT_NATIVE_SDK_COMPONENT_CONTRACT_HPP
#define VIX_CLI_PROJECT_NATIVE_SDK_COMPONENT_CONTRACT_HPP

#include <array>
#include <string_view>

namespace vix::cli::project::native
{
  struct SdkComponentContract
  {
    std::string_view name;
    std::string_view cmakeComponent;
    std::string_view cmakeTarget;
  };

  inline constexpr std::array<SdkComponentContract, 8> sdkComponentContracts{{
    {"Standard", "Standard", "vix::vix_standard"},
    {"Files", "Files", "vix::vix_files"},
    {"Process", "Process", "vix::vix_process"},
    {"Network", "Network", "vix::vix_network"},
    {"Concurrency", "Concurrency", "vix::vix_concurrency"},
    {"TLS", "TLSExperimental", "vix::tls_experimental"},
    {"HTTP", "HTTPExperimental", "vix::http_experimental"},
    {"HTTPS", "HTTPSTLSExperimental", "vix::http_tls_experimental"},
  }};

  [[nodiscard]] constexpr const SdkComponentContract *
  find_sdk_component(std::string_view name) noexcept
  {
    for (const auto &component : sdkComponentContracts)
      if (component.name == name)
        return &component;
    return nullptr;
  }
} // namespace vix::cli::project::native

#endif
