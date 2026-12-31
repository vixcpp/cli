#include <vix/cli/commands/UpgradeCommand.hpp>
#include <vix/env/Legacy.hpp>

#include <vix/cli/distribution/Runtime.hpp>
#include <vix/cli/util/NativePathText.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <string_view>
#include <vix/cli/Style.hpp>
#include <vix/cli/util/OperationProgress.hpp>
#include <vix/cli/diagnostics/IssueAdapters.hpp>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace vix::commands
{
  namespace
  {
    namespace fs = std::filesystem;
    using namespace vix::cli::distribution;

    std::string version_text(const vix::cli::project::native::Version &version)
    {
      auto value = std::to_string(version.major) + "." + std::to_string(version.minor) + "." + std::to_string(version.patch);
      if (version.prerelease)
        value += "-" + *version.prerelease;
      return value;
    }

    std::optional<fs::path> environment_path(const wchar_t *wideName, const char *narrowName)
    {
#ifdef _WIN32
      (void)narrowName;
      const DWORD size = GetEnvironmentVariableW(wideName, nullptr, 0);
      if (size == 0)
        return std::nullopt;
      std::wstring value(size, L'\0');
      const DWORD written = GetEnvironmentVariableW(wideName, value.data(), size);
      if (written == 0 || written >= size)
        return std::nullopt;
      value.resize(written);
      return fs::path{value};
#else
      (void)wideName;
      const char *value = vix::env::legacy::getenv(narrowName);
      if (!value || !*value)
        return std::nullopt;
      return fs::path{value};
#endif
    }

    fs::path resolve_executable(const fs::path &requested)
    {
      if (requested.empty())
        return {};
      std::error_code ec;
      if (requested.has_parent_path())
      {
        const auto resolved = fs::canonical(requested, ec);
        return ec ? fs::path{} : resolved;
      }
      const auto pathValue = environment_path(L"PATH", "PATH");
      if (!pathValue)
        return {};
      const auto paths = pathValue->native();
#ifdef _WIN32
      constexpr typename fs::path::value_type separator = L';';
#else
      constexpr typename fs::path::value_type separator = ':';
#endif
      std::size_t offset = 0;
      while (offset <= paths.size())
      {
        const auto end = paths.find(separator, offset);
        const auto directory =
            paths.substr(offset, end == fs::path::string_type::npos ? fs::path::string_type::npos
                                                                    : end - offset);
        fs::path searchDirectory;
        if (directory.empty())
        {
#ifdef _WIN32
          searchDirectory = L".";
#else
          searchDirectory = ".";
#endif
        }
        else
          searchDirectory = fs::path{directory};
        const auto candidate = searchDirectory / requested;
        ec.clear();
        if (fs::is_regular_file(candidate, ec) && !ec)
        {
          const auto resolved = fs::canonical(candidate, ec);
          if (!ec)
            return resolved;
        }
        if (end == fs::path::string_type::npos)
          break;
        offset = end + 1;
      }
      return {};
    }

    fs::path cli_executable()
    {
      const auto requested = environment_path(L"VIX_CLI_PATH", "VIX_CLI_PATH");
      return requested ? resolve_executable(*requested) : fs::path{};
    }

    fs::path receipt_path_for_executable(const fs::path &executable)
    {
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
      if (const auto configured = environment_path(L"VIX_INSTALL_RECEIPT", "VIX_INSTALL_RECEIPT");
          configured && fs::is_regular_file(*configured))
        return *configured;
      const auto systemPrefixReceipt = executable.parent_path().parent_path() / "share" / "vix" / "install.toml";
      if (fs::is_regular_file(systemPrefixReceipt))
        return systemPrefixReceipt;
      if (const auto xdg = environment_path(L"XDG_DATA_HOME", "XDG_DATA_HOME"))
      {
        const auto receipt = *xdg / "vix" / "install.toml";
        if (fs::is_regular_file(receipt))
          return receipt;
      }
      if (const auto home = environment_path(L"HOME", "HOME"))
      {
        const auto receipt = *home / ".local" / "share" / "vix" / "install.toml";
        if (fs::is_regular_file(receipt))
          return receipt;
      }
      return {};
    }
  }

  int UpgradeCommand::run(const std::vector<std::string> &args)
  {
    if (!args.empty())
    {
      vix::cli::style::error(std::string("Usage: vix upgrade"), vix::cli::diagnostics::Category::arguments);
      return 2;
    }
    vix::cli::style::message(std::cerr, vix::cli::style::MessageKind::warning,
                            "warning: vix upgrade is experimental");
    const auto runningExecutable = cli_executable();
    const auto receiptPath = receipt_path_for_executable(runningExecutable);
    if (receiptPath.empty())
    {
      vix::cli::style::error("This Vix installation is not managed. Update a manually extracted distribution by replacing its archive, or use its external package manager.", vix::cli::diagnostics::Category::toolchain);
      return 1;
    }
    std::error_code receiptError;
    const auto receiptStatus = fs::symlink_status(receiptPath, receiptError);
    const auto receiptSize = fs::file_size(receiptPath, receiptError);
    if (receiptError || !fs::is_regular_file(receiptStatus) || fs::is_symlink(receiptStatus) ||
        receiptSize > maximum_install_receipt_bytes)
    {
      auto finding = vix::cli::diagnostics::from_distribution_error(Error{
          ErrorCode::invalid_receipt, "installation receipt is unavailable, unsafe, or too large"});
      vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain,
                                                std::cerr);
      return 1;
    }
#ifdef _WIN32
    const DWORD receiptAttributes = GetFileAttributesW(receiptPath.c_str());
    if (receiptAttributes == INVALID_FILE_ATTRIBUTES ||
        (receiptAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
    {
      auto finding = vix::cli::diagnostics::from_distribution_error(
          Error{ErrorCode::invalid_receipt, "installation receipt is unavailable or unsafe"});
      vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain,
                                                std::cerr);
      return 1;
    }
#endif
    std::ifstream receiptInput(receiptPath, std::ios::binary);
    std::string receiptText(static_cast<std::size_t>(receiptSize), '\0');
    receiptInput.read(receiptText.data(), static_cast<std::streamsize>(receiptText.size()));
    const bool receiptRead = receiptInput.good() &&
                             static_cast<std::size_t>(receiptInput.gcount()) == receiptText.size();
    char receiptExtra{};
    const bool receiptGrew = static_cast<bool>(receiptInput.get(receiptExtra));
    if (!receiptRead || receiptGrew || (!receiptInput.eof() && receiptInput.bad()))
    {
      auto finding = vix::cli::diagnostics::from_distribution_error(
          Error{ErrorCode::invalid_receipt, "installation receipt changed while being read"});
      vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain,
                                                std::cerr);
      return 1;
    }
    const auto receipt = parse_install_receipt(receiptText);
    if (!receipt.valid())
    {
      { auto finding = vix::cli::diagnostics::from_distribution_error(*receipt.error); finding.notes.push_back("vix: upgrade failed: "); vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr); }
      return 1;
    }
    const fs::path root = vix::cli::util::native_path_from_text(receipt.value->installationRoot);
    const auto previousVersion = version_text(receipt.value->version);
    if (root.empty())
    {
      vix::cli::style::error(std::string("vix: upgrade failed: installation receipt has no installation root."), vix::cli::diagnostics::Category::toolchain);
      return 1;
    }
    if (receipt.value->installKind == InstallKind::managed)
    {
      if (receipt.value->generation != "current")
      {
        auto finding = vix::cli::diagnostics::from_distribution_error(Error{
            ErrorCode::wrong_generation, "this Vix distribution generation cannot self-upgrade"});
        vix::cli::diagnostics::present_diagnostic(
            finding, vix::cli::diagnostics::Category::toolchain, std::cerr);
        return 1;
      }
#ifdef _WIN32
      auto finding = vix::cli::diagnostics::from_distribution_error(
          Error{ErrorCode::activation_failed, "managed self-upgrade is not supported on Windows yet"});
      vix::cli::diagnostics::present_diagnostic(
          finding, vix::cli::diagnostics::Category::toolchain, std::cerr);
      return 1;
#endif
      std::error_code ec;
      if (runningExecutable.empty())
      {
        vix::cli::style::error(std::string("vix: cannot identify the running managed executable."), vix::cli::diagnostics::Category::toolchain);
        return 1;
      }
#ifdef _WIN32
      const auto activeExecutable = fs::canonical(root / "current" / "bin" / "vix.exe", ec);
#else
      const auto activeExecutable = fs::canonical(root / "current" / "bin" / "vix", ec);
#endif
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
    vix::cli::util::OperationProgress progress{"Checking for Vix updates"};
    const auto result = runtime.run(receiptPath, trustPath, *host.value);
    progress.finish();
    if (!result.valid())
    {
      { auto finding = vix::cli::diagnostics::from_distribution_error(*result.error); finding.notes.push_back("vix: upgrade failed: "); vix::cli::diagnostics::present_diagnostic(finding, vix::cli::diagnostics::Category::toolchain, std::cerr); }
      return 1;
    }
    switch (result.value->kind)
    {
    case RuntimeOutcomeKind::already_current:
      vix::cli::style::message(std::cout, vix::cli::style::MessageKind::success,
        "Up to date Vix " + result.value->version.value_or("current"));
      return 0;
    case RuntimeOutcomeKind::upgraded:
      vix::cli::style::message(std::cout, vix::cli::style::MessageKind::success,
        "Updated Vix " + previousVersion + " -> " + result.value->version.value_or("the new version"));
      return 0;
    case RuntimeOutcomeKind::externally_managed:
      vix::cli::style::error(std::string("This Vix installation is managed externally") + (result.value->externalOwner ? " by " + *result.value->externalOwner : std::string{}) + ". Use that package manager to upgrade it.", vix::cli::diagnostics::Category::toolchain);
      return 1;
    case RuntimeOutcomeKind::unmanaged_install:
      vix::cli::style::error("This Vix installation is not managed; replace it using its original installation method.", vix::cli::diagnostics::Category::toolchain);
      return 1;
    }
    return 1;
  }

  int UpgradeCommand::help()
  {
    std::cout << "Usage:\n  vix upgrade\n\nExperimental upgrade of a managed Vix installation.\n"
                 "Manually extracted and externally managed distributions are updated by their owner.\n";
    return 0;
  }
}
