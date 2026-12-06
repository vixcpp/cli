#include <vix/cli/commands/UpgradeCommand.hpp>
#include <vix/env/Legacy.hpp>

#include <vix/cli/distribution/Runtime.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vix/cli/diagnostics/IssueAdapters.hpp>
#include <vix/cli/Style.hpp>
#include <iterator>

namespace vix::commands
{
  namespace
  {
#ifndef _WIN32
    namespace fs = std::filesystem;
    using namespace vix::cli::distribution;

    std::string version_text(const vix::cli::project::native::Version &version)
    {
      auto value = std::to_string(version.major) + "." + std::to_string(version.minor) + "." + std::to_string(version.patch);
      if (version.prerelease)
        value += "-" + *version.prerelease;
      return value;
    }

    fs::path resolve_executable(const char *rawExecutable)
    {
      if (!rawExecutable || !*rawExecutable)
        return {};
      std::error_code ec;
      const fs::path requested{rawExecutable};
      if (requested.has_parent_path())
      {
        const auto resolved = fs::canonical(requested, ec);
        return ec ? fs::path{} : resolved;
      }
      const char *pathValue = vix::env::legacy::getenv("PATH");
      if (!pathValue)
        return {};
      std::string paths{pathValue};
      std::size_t offset = 0;
      while (offset <= paths.size())
      {
        const auto separator = paths.find(':', offset);
        const auto directory = paths.substr(offset, separator == std::string::npos ? std::string::npos : separator - offset);
        const auto candidate = fs::path{directory.empty() ? "." : directory} / requested;
        ec.clear();
        if (fs::is_regular_file(candidate, ec) && !ec)
        {
          const auto resolved = fs::canonical(candidate, ec);
          if (!ec)
            return resolved;
        }
        if (separator == std::string::npos)
          break;
        offset = separator + 1;
      }
      return {};
    }

    fs::path receipt_path_for_executable(const char *rawExecutable)
    {
      const auto executable = resolve_executable(rawExecutable);
      if (executable.empty())
        return {};
      std::error_code ec;
      auto candidate = executable.parent_path();
      while (!candidate.empty())
      {
        if (fs::is_regular_file(candidate / "install.toml", ec) && !ec)
          return candidate / "install.toml";
        ec.clear();
        const auto parent = candidate.parent_path();
        if (parent == candidate)
          break;
        candidate = parent;
      }
      if (const char *receipt = vix::env::legacy::getenv("VIX_INSTALL_RECEIPT"); receipt && *receipt && fs::is_regular_file(receipt))
        return fs::path{receipt};
      const auto systemPrefixReceipt = executable.parent_path().parent_path() / "share" / "vix" / "install.toml";
      if (fs::is_regular_file(systemPrefixReceipt))
        return systemPrefixReceipt;
      if (const char *xdg = vix::env::legacy::getenv("XDG_DATA_HOME"); xdg && *xdg)
      {
        const auto receipt = fs::path{xdg} / "vix" / "install.toml";
        if (fs::is_regular_file(receipt))
          return receipt;
      }
      if (const char *home = vix::env::legacy::getenv("HOME"); home && *home)
      {
        const auto receipt = fs::path{home} / ".local" / "share" / "vix" / "install.toml";
        if (fs::is_regular_file(receipt))
          return receipt;
      }
      return {};
    }
#endif
  }

  int UpgradeCommand::run(const std::vector<std::string> &args)
  {
    if (!args.empty())
    {
      vix::cli::style::error(std::string("Usage: vix upgrade"), vix::cli::diagnostics::Category::arguments);
      return 2;
    }
#ifdef _WIN32
    vix::cli::style::error(std::string("vix: managed self-upgrade is not supported on this platform yet."), vix::cli::diagnostics::Category::toolchain);
    return 1;
#else
    const auto receiptPath = receipt_path_for_executable(vix::env::legacy::getenv("VIX_CLI_PATH"));
    if (receiptPath.empty())
    {
      vix::cli::style::error("vix: installation receipt is unavailable; reinstall through a managed distribution before using upgrade.", vix::cli::diagnostics::Category::toolchain);
      return 1;
    }
    std::ifstream receiptInput(receiptPath, std::ios::binary);
    const std::string receiptText{std::istreambuf_iterator<char>{receiptInput}, std::istreambuf_iterator<char>{}};
    const auto receipt = parse_install_receipt(receiptText);
    if (!receipt.valid())
    {
      { auto finding = vix::cli::diagnostics::from_distribution_error(*receipt.error); finding.notes.push_back("vix: upgrade failed: "); vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr); }
      return 1;
    }
    const fs::path root{receipt.value->installationRoot};
    const auto previousVersion = version_text(receipt.value->version);
    if (root.empty())
    {
      vix::cli::style::error(std::string("vix: upgrade failed: installation receipt has no installation root."), vix::cli::diagnostics::Category::toolchain);
      return 1;
    }
    if (receipt.value->installKind == InstallKind::managed)
    {
      std::error_code ec;
      const auto runningExecutable = resolve_executable(vix::env::legacy::getenv("VIX_CLI_PATH"));
      if (runningExecutable.empty())
      {
        vix::cli::style::error(std::string("vix: cannot identify the running managed executable."), vix::cli::diagnostics::Category::toolchain);
        return 1;
      }
      const auto activeExecutable = fs::canonical(root / "current" / "bin" / "vix", ec);
      if (ec || runningExecutable != activeExecutable)
      {
        vix::cli::style::error(std::string("vix: installation receipt does not match the active managed executable."), vix::cli::diagnostics::Category::toolchain);
        return 1;
      }
    }

    const auto configPath = distribution_source_config_path(root / "current");
    if (!configPath.valid())
    {
      { auto finding = vix::cli::diagnostics::from_distribution_error(*configPath.error); finding.notes.push_back("vix: "); vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr); }
      return 1;
    }
    const auto config = load_distribution_source_config(*configPath.value);
    if (receipt.value->installKind == InstallKind::managed && !config.valid())
    {
      { auto finding = vix::cli::diagnostics::from_distribution_error(*config.error); finding.notes.push_back("vix: upgrade failed: "); vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr); }
      return 1;
    }
    DistributionSourceConfig sourceConfig;
    if (config.valid())
      sourceConfig = *config.value;
    HttpsReleaseManifestSource source{std::move(sourceConfig)};
    HttpsDistributionArtifactFetcher fetcher;
    SafeTarGzExtractor extractor;
    PosixInstallationActivator activator{root};
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto trustPath = root / "current" / "share" / "vix" / "trust" / "releases.toml";
    const auto host = detect_host_platform();
    if (!host.valid())
    {
      { auto finding = vix::cli::diagnostics::from_distribution_error(*host.error); finding.notes.push_back("vix: upgrade failed: "); vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr); }
      return 1;
    }
    const auto result = runtime.run(receiptPath, trustPath, *host.value);
    if (!result.valid())
    {
      { auto finding = vix::cli::diagnostics::from_distribution_error(*result.error); finding.notes.push_back("vix: upgrade failed: "); vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr); }
      return 1;
    }
    switch (result.value->kind)
    {
    case RuntimeOutcomeKind::already_current:
      std::cout << "Vix " << result.value->version.value_or("current") << " is already up to date.\n";
      return 0;
    case RuntimeOutcomeKind::upgraded:
      std::cout << "Vix upgraded from " << previousVersion << " to "
                << result.value->version.value_or("the new version") << ".\n";
      return 0;
    case RuntimeOutcomeKind::externally_managed:
      vix::cli::style::error(std::string("This Vix installation is managed externally") + (result.value->externalOwner ? " by " + *result.value->externalOwner : std::string{}) + ". Use that package manager to upgrade it.", vix::cli::diagnostics::Category::toolchain);
      return 1;
    case RuntimeOutcomeKind::unmanaged_install:
      vix::cli::style::error("This Vix installation is not managed; replace it using its original installation method.", vix::cli::diagnostics::Category::toolchain);
      return 1;
    }
    return 1;
#endif
  }

  int UpgradeCommand::help()
  {
    std::cout << "Usage:\n  vix upgrade\n\nUpgrade a managed current-Vix installation.\n";
    return 0;
  }
}
