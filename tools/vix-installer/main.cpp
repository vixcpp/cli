#include <vix/cli/distribution/Runtime.hpp>
#include <vix/cli/distribution/DevelopmentReadiness.hpp>
#include <vix/cli/project/native/SdkUsage.hpp>
#include <vix/engine/NativePlatform.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix_installer_provisioned.hpp>

#include <iostream>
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
      const auto readiness = d::inspect_development_readiness(request);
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
  if (argc != 1 && !validateOnly)
  {
    vix::cli::style::error(std::string("Usage: vix-installer [--validate-provisioning]"), vix::cli::diagnostics::Category::arguments);
    return 2;
  }
  try
  {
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
    ManagedExecutableExposure pathExposure{*exposed.value};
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
    if (report_development_readiness(result.value->installationRoot, result.value->version)) return 130;
    return 0;
  }
  catch (const std::exception &error)
  {
    vix::cli::style::error(std::string("vix-installer: installation failed: ") + error.what(), vix::cli::diagnostics::Category::toolchain);
    return 1;
  }
}
