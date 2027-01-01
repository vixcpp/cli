#include <vix/cli/distribution/Runtime.hpp>
#include <vix/cli/distribution/DevelopmentReadiness.hpp>
#include <vix/cli/project/native/SdkUsage.hpp>
#include <vix/engine/NativePlatform.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/cli/util/ToolchainProviderConsent.hpp>
#include <vix_installer_provisioned.hpp>

#include <iostream>
#include <array>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <vix/cli/diagnostics/IssueAdapters.hpp>
#include <vix/cli/Style.hpp>
#include <vector>

namespace
{
  bool report_development_readiness(const std::filesystem::path &root, const std::string &version)
  {
    namespace d = vix::cli::distribution;
    namespace p = vix::cli::project::native;
    std::string issue;
    bool interrupted = false;
    const auto sdk = p::load_native_sdk_usage(root / "versions" / version,
        {"Standard", "Files"}, issue, false, vix::engine::native::native_host_source_platform());
    if (sdk)
    {
      d::DevelopmentReadinessRequest request;
      request.scratchParent = root; request.sdk = *sdk;
      request.forwardInterrupts = true;
      request.configurationInputs = p::native_sdk_configuration_inputs(*sdk);
      auto readiness = d::inspect_development_readiness(request);
      if (!readiness.ready() && !readiness.cancelled && !readiness.explicitSelectionUnavailable &&
          !readiness.unavailableTools.empty())
      {
        const auto host = d::detect_host_platform();
        if (host.valid())
        {
          d::ToolchainProviderRequest provider;
          provider.host = *host.value; provider.missing = readiness.unavailableTools;
          provider.workingDirectory = std::filesystem::absolute(root);
          bool observed = true;
          if (provider.host.operatingSystem == "linux")
          {
            const auto family = d::observe_linux_package_family();
            observed = family.valid();
            if (observed) provider.linuxFamily = *family.value;
          }
          const auto plan = observed ? d::plan_toolchain_provider(provider) : d::Result<d::ToolchainProviderPlan>{};
          if (plan.valid())
          {
#ifdef _WIN32
            const bool interactive = _isatty(_fileno(stdin)) != 0 && _isatty(_fileno(stdout)) != 0;
#else
            const bool interactive = ::isatty(STDIN_FILENO) != 0 && ::isatty(STDOUT_FILENO) != 0;
#endif
            const auto permission = vix::cli::util::request_toolchain_provider_consent(*plan.value, std::cin, std::cout, interactive);
            if (permission != d::ToolchainProviderPermission::denied)
            {
              vix::engine::process::ObservationOptions options;
              options.inheritOutput = true; options.forwardInterrupts = true;
              options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
              const auto provided = d::execute_toolchain_provider(*plan.value, permission, options);
              if (provided.valid() && provided.value->interrupted) return true;
              // Vendor exit zero is not readiness; asynchronous vendor UI may
              // still be active. Fresh Engine evidence is always required.
              readiness = d::inspect_development_readiness(request);
              if (!provided.valid()) readiness.issue += "; " + provided.error->message;
              else if (provided.value->exitCode != 0) readiness.issue += "; system provider did not complete successfully";
            }
          }
        }
      }
      if (readiness.ready())
      {
        std::cout << "Native C/C++ development environment and Vix SDK probe are ready.\n";
        return false;
      }
      issue = readiness.issue;
      interrupted = readiness.cancelled;
    }
    vix::cli::diagnostics::Diagnostic finding;
    finding.severity = vix::diagnostics::Severity::warning;
    finding.identity = "toolchain.environment_not_ready";
    finding.title = "Vix is installed; the native development environment is not ready.";
    finding.notes.push_back(issue);
    finding.notes.push_back("Configure a compatible C/C++ toolchain and SDK before compiling a project.");
    vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr);
    return interrupted;
  }

  std::vector<unsigned char> decode_hex(std::string_view text)
  {
    if (text.empty() || text.size() % 2 != 0)
      return {};
    const auto nibble = [](char value) -> int
    {
      if (value >= '0' && value <= '9') return value - '0';
      if (value >= 'a' && value <= 'f') return value - 'a' + 10;
      if (value >= 'A' && value <= 'F') return value - 'A' + 10;
      return -1;
    };
    std::vector<unsigned char> bytes;
    bytes.reserve(text.size() / 2);
    for (std::size_t index = 0; index < text.size(); index += 2)
    {
      const int high = nibble(text[index]);
      const int low = nibble(text[index + 1]);
      if (high < 0 || low < 0)
        return {};
      bytes.push_back(static_cast<unsigned char>((high << 4) | low));
    }
    return bytes;
  }
}

int main(int argc, char **argv)
{
  using namespace vix::cli::distribution;
  const bool validateOnly = argc == 2 && std::string_view{argv[1]} == "--validate-provisioning";
  const bool uninstall = argc == 2 && std::string_view{argv[1]} == "--uninstall";
  if (argc != 1 && !validateOnly && !uninstall)
  {
    vix::cli::style::error(std::string("Usage: vix-installer [--validate-provisioning | --uninstall]"), vix::cli::diagnostics::Category::arguments);
    return 2;
  }
  try
  {
    if (uninstall)
    {
      // Local removal does not require a release source, signing authority,
      // network, compiler or provider. Only this managed installation is owned.
      const auto host = detect_host_platform();
      const auto home = default_managed_vix_home(), exposed = default_vix_executable_path();
      if (!host.valid() || !home.valid() || !exposed.valid())
      {
        const auto &error = !host.valid() ? host.error.value() : !home.valid() ? home.error.value() : exposed.error.value();
        vix::cli::diagnostics::present_diagnostic(vix::cli::diagnostics::from_distribution_error(error), vix::cli::diagnostics::Category::toolchain, std::cerr);
        return 1;
      }
      const auto result = uninstall_managed_distribution(*home.value, *exposed.value, *host.value);
      if (!result.valid())
      {
        vix::cli::diagnostics::present_diagnostic(vix::cli::diagnostics::from_distribution_error(*result.error), vix::cli::diagnostics::Category::toolchain, std::cerr);
        return 1;
      }
      std::cout << (result.value->alreadyAbsent ? "No active managed installation remains.\n" : "Managed Vix installation removed.\n");
      if (!result.value->preservedVersions.empty())
        std::cout << "Preserved version entries without removal ownership: " << result.value->preservedVersions.size() << '\n';
      if (result.value->unmanagedRecoveryExecutable)
        std::cout << "Unmanaged executable recovery copy preserved: " << vix::cli::util::native_path_text(*result.value->unmanagedRecoveryExecutable) << '\n';
      std::cout << "Projects, shared caches, configuration and system toolchains are preserved.\n";
#ifdef _WIN32
      DWORD_PTR notified = 0;
      (void)SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Environment"),
          SMTO_ABORTIFHUNG, 2000, &notified);
#endif
      return 0;
    }
    const auto sourceBytes = decode_hex(vix_installer::provisioned::distribution_source_hex);
    const auto trustBytes = decode_hex(vix_installer::provisioned::release_trust_hex);
    const std::string sourceText{sourceBytes.begin(), sourceBytes.end()};
    const std::string trustText{trustBytes.begin(), trustBytes.end()};
    const auto sourceConfig = parse_distribution_source_config(sourceText);
    if (!sourceConfig.valid())
    {
      { auto finding = vix::cli::diagnostics::from_distribution_error(*sourceConfig.error); finding.notes.push_back("vix-installer: official distribution source was not provisioned: "); vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr); }
      return 1;
    }
    const auto trustStore = parse_release_trust_store(trustText);
    if (!trustStore.valid())
    {
      { auto finding = vix::cli::diagnostics::from_distribution_error(*trustStore.error); finding.notes.push_back("vix-installer: trusted release authority was not provisioned: "); vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr); }
      return 1;
    }
    if (validateOnly)
    {
      std::cout << "Installer trust and stable source are provisioned.\n";
      return 0;
    }
    const auto host = detect_host_platform();
    const auto home = default_managed_vix_home();
    const auto exposed = default_vix_executable_path();
    if (!host.valid() || !home.valid() || !exposed.valid())
    {
      const auto &error = !host.valid() ? host.error.value() : !home.valid() ? home.error.value() : exposed.error.value();
      vix::cli::diagnostics::present_diagnostic(vix::cli::diagnostics::from_distribution_error(error), vix::cli::diagnostics::Category::toolchain, std::cerr);
      return 1;
    }

    HttpsReleaseManifestSource source{*sourceConfig.value};
    HttpsDistributionArtifactFetcher fetcher;
    SafeDistributionArchiveExtractor extractor;
    ManagedInstallationActivator activator{*home.value};
    std::optional<UnmanagedExecutableObservation> replacement;
#ifndef _WIN32
    std::error_code exposureError;
    const auto entryStatus = std::filesystem::symlink_status(*exposed.value, exposureError);
    if (!exposureError && std::filesystem::exists(entryStatus))
    {
      const auto current = *home.value / "current/bin/vix";
      const auto previous = std::filesystem::is_symlink(entryStatus) ?
          std::filesystem::read_symlink(*exposed.value, exposureError) : std::filesystem::path{};
      const bool alreadyManaged = !exposureError && !previous.empty() &&
          (exposed.value->parent_path() / previous).lexically_normal() == current.lexically_normal();
      if (!alreadyManaged)
      {
        const auto observed = inspect_unmanaged_executable(*exposed.value);
        if (!observed.valid())
        {
          vix::cli::diagnostics::present_diagnostic(vix::cli::diagnostics::from_distribution_error(*observed.error),
              vix::cli::diagnostics::Category::toolchain, std::cerr);
          return 1;
        }
        if (::isatty(STDIN_FILENO) == 0 || ::isatty(STDOUT_FILENO) == 0)
        {
          vix::cli::diagnostics::present_diagnostic(vix::cli::diagnostics::from_distribution_error(
              {ErrorCode::unmanaged_install, "Existing unmanaged Vix is preserved; interactive replacement approval is required."}),
              vix::cli::diagnostics::Category::toolchain, std::cerr);
          return 1;
        }
        std::cout << "Existing unmanaged PATH entry: " << vix::cli::util::native_path_text(observed.value->path)
                  << "\nObserved SHA-256: " << observed.value->sha256
                  << "\nPreserve it at the adjacent .before-vix-managed backup and replace the PATH entry with managed Vix? [y/N] " << std::flush;
        std::array<char, 32> answer{};
        if (!std::cin.getline(answer.data(), static_cast<std::streamsize>(answer.size())) ||
            (std::string_view{answer.data()} != "y" && std::string_view{answer.data()} != "Y" &&
             std::string_view{answer.data()} != "yes" && std::string_view{answer.data()} != "YES"))
        { std::cout << "Existing Vix installation preserved.\n"; return 1; }
        replacement = *observed.value;
      }
    }
    else if (exposureError && exposureError != std::errc::no_such_file_or_directory)
    {
      vix::cli::diagnostics::present_diagnostic(vix::cli::diagnostics::from_distribution_error(
          {ErrorCode::executable_exposure_failed, "Existing Vix executable entry could not be inspected safely."}),
          vix::cli::diagnostics::Category::toolchain, std::cerr);
      return 1;
    }
#endif
    ManagedExecutableExposure pathExposure{*exposed.value, std::move(replacement)};
    ManagedInstallerRuntime runtime{source, fetcher, extractor, activator, pathExposure};
    const auto result = runtime.install(*home.value, *trustStore.value, *exposed.value, *host.value, "stable");
    if (!result.valid())
    {
      { auto finding = vix::cli::diagnostics::from_distribution_error(*result.error); finding.notes.push_back("vix-installer: "); vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr); }
      return 1;
    }
    std::cout << "Installed Vix " << result.value->version << " at "
              << vix::cli::util::native_path_text(result.value->installationRoot)
              << "\nExecutable: " << vix::cli::util::native_path_text(result.value->exposedExecutable) << '\n';
#ifdef _WIN32
    const auto registered = register_windows_managed_user_path(result.value->installationRoot);
    if (!registered.valid())
    {
      auto finding = vix::cli::diagnostics::from_distribution_error(*registered.error);
      finding.notes.push_back("Installed files remain available through the reported absolute executable path.");
      vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr);
      return 1;
    }
    // Notification runs after all installation/registry locks are released.
    DWORD_PTR notified = 0;
    (void)SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(L"Environment"),
        SMTO_ABORTIFHUNG, 2000, &notified);
    const auto selected = vix::engine::native::resolve_native_executable("vix.exe", std::filesystem::current_path(), nullptr);
    std::error_code selectionError;
    if (!selected || !std::filesystem::equivalent(*selected, result.value->exposedExecutable, selectionError) || selectionError)
      std::cout << "Open a new terminal to use the managed Vix executable; the current terminal PATH selects another entry or none.\n";
#endif
    if (report_development_readiness(result.value->installationRoot, result.value->version)) return 130;
    return 0;
  }
  catch (const std::exception &error)
  {
    vix::cli::style::error(std::string("vix-installer: installation failed: ") + error.what(), vix::cli::diagnostics::Category::toolchain);
    return 1;
  }
}
