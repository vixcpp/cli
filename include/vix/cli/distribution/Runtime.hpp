#ifndef VIX_CLI_DISTRIBUTION_RUNTIME_HPP
#define VIX_CLI_DISTRIBUTION_RUNTIME_HPP

#include <vix/cli/distribution/Distribution.hpp>

#include <map>

namespace vix::cli::distribution
{
  inline constexpr std::uint64_t maximum_distribution_archive_bytes = 512ull * 1024ull * 1024ull;
  struct ChannelSource
  {
    std::string manifest;
    std::string signature;
  };

  struct DistributionSourceConfig
  {
    std::int64_t format{1};
    std::map<std::string, ChannelSource> channels;
  };

  Result<DistributionSourceConfig> parse_distribution_source_config(const std::string &text);
  Result<DistributionSourceConfig> load_distribution_source_config(const std::filesystem::path &path);
  Result<std::filesystem::path> distribution_source_config_path(const std::filesystem::path &versionRoot);

  class HttpsReleaseManifestSource final : public ReleaseManifestSource
  {
  public:
    explicit HttpsReleaseManifestSource(DistributionSourceConfig config) : config_(std::move(config)) {}
    Result<SignedReleaseManifest> fetch(const std::string &channel) override;

  private:
    DistributionSourceConfig config_;
  };

  class HttpsDistributionArtifactFetcher final : public DistributionArtifactFetcher
  {
  public:
    explicit HttpsDistributionArtifactFetcher(std::uint64_t maximumBytes = maximum_distribution_archive_bytes)
        : maximumBytes_(maximumBytes) {}
    Result<std::filesystem::path> fetch(const std::string &location, const std::filesystem::path &stagingPath) override;

  private:
    std::uint64_t maximumBytes_;
  };

  class ManagedInstallationActivator final : public InstallationActivator
  {
  public:
    explicit ManagedInstallationActivator(std::filesystem::path root) : root_(std::move(root)) {}
    Result<std::optional<std::string>> current_version() override;
    Result<Unit> activate(const std::string &version) override;
    Result<Unit> rollback(const std::optional<std::string> &previousVersion) override;

  private:
    std::filesystem::path root_;
  };
  using PosixInstallationActivator = ManagedInstallationActivator;

  class ExecutableExposure
  {
  public:
    virtual ~ExecutableExposure() = default;
    virtual Result<Unit> expose(const std::filesystem::path &installationRoot,
                                const std::filesystem::path &activeExecutable) = 0;
  };

  struct BootstrapOutcome
  {
    std::string version;
    std::filesystem::path installationRoot;
    std::filesystem::path exposedExecutable;
  };

  class ManagedInstallerRuntime
  {
  public:
    ManagedInstallerRuntime(ReleaseManifestSource &source, DistributionArtifactFetcher &fetcher,
                            ArchiveExtractor &extractor, InstallationActivator &activator,
                            ExecutableExposure &exposure)
        : source_(source), fetcher_(fetcher), extractor_(extractor), activator_(activator), exposure_(exposure) {}

    Result<BootstrapOutcome> install(const std::filesystem::path &installationRoot,
                                     const ReleaseTrustStore &trustStore,
                                     const std::filesystem::path &exposedExecutable,
                                     const HostPlatform &host, const std::string &channel = "stable");

  private:
    ReleaseManifestSource &source_;
    DistributionArtifactFetcher &fetcher_;
    ArchiveExtractor &extractor_;
    InstallationActivator &activator_;
    ExecutableExposure &exposure_;
  };

  Result<std::filesystem::path> default_managed_vix_home();
  Result<std::filesystem::path> default_vix_executable_path();

  struct UnmanagedExecutableObservation
  {
    std::filesystem::path path;
    std::filesystem::path resolvedExecutable;
    std::optional<std::filesystem::path> symbolicTarget;
    std::string sha256;
    std::uintmax_t bytes{0};
    std::filesystem::perms permissions{std::filesystem::perms::unknown};
    bool operator==(const UnmanagedExecutableObservation &) const = default;
  };
  // Read-only observation of a user-owned POSIX PATH entry. No execution,
  // acquisition, replacement or approval. Managed/external receipts are refused.
  // The observation certifies content correspondence, not release authenticity.
  [[nodiscard]] Result<UnmanagedExecutableObservation> inspect_unmanaged_executable(
      const std::filesystem::path &path);

  // Post-install Windows user-PATH registration. Requires an already managed
  // installation and the published executable junction. No machine PATH change,
  // tool installation, shell execution or parent environment mutation. Repeated
  // calls reobserve registry state; stored intent is never a success certificate.
  [[nodiscard]] Result<Unit> register_windows_managed_user_path(const std::filesystem::path &installationRoot);

  struct ManagedUninstallationOutcome
  {
    std::vector<std::string> removedVersions;
    std::vector<std::string> preservedVersions;
    std::optional<std::filesystem::path> unmanagedRecoveryExecutable;
    bool alreadyAbsent{false};
  };
  // Explicit local removal only. Authenticated installation inventories and
  // fresh content observations establish ownership; unknown content is never
  // recursively deleted. Shared caches, projects and system tools are outside
  // this operation. An interrupted removal is resumed from its durable intent.
  [[nodiscard]] Result<ManagedUninstallationOutcome> uninstall_managed_distribution(
      const std::filesystem::path &installationRoot, const std::filesystem::path &exposedExecutable,
      const HostPlatform &host);

  class ManagedExecutableExposure final : public ExecutableExposure
  {
  public:
    explicit ManagedExecutableExposure(std::filesystem::path path,
        std::optional<UnmanagedExecutableObservation> approvedReplacement = {})
        : path_(std::move(path)), approvedReplacement_(std::move(approvedReplacement)) {}
    Result<Unit> expose(const std::filesystem::path &installationRoot,
                        const std::filesystem::path &activeExecutable) override;

  private:
    std::filesystem::path path_;
    std::optional<UnmanagedExecutableObservation> approvedReplacement_;
  };
  using PosixExecutableExposure = ManagedExecutableExposure;

  enum class RuntimeOutcomeKind { already_current, upgraded, externally_managed, unmanaged_install };
  struct RuntimeOutcome
  {
    RuntimeOutcomeKind kind{RuntimeOutcomeKind::already_current};
    std::optional<std::string> externalOwner;
    std::optional<std::string> version;
  };

  class UpgradeRuntime
  {
  public:
    UpgradeRuntime(ReleaseManifestSource &source, DistributionArtifactFetcher &fetcher,
                   ArchiveExtractor &extractor, InstallationActivator &activator)
        : source_(source), fetcher_(fetcher), extractor_(extractor), activator_(activator) {}

    Result<RuntimeOutcome> run(const std::filesystem::path &receiptPath,
                               const std::filesystem::path &trustStorePath,
                               const HostPlatform &host);

  private:
    friend class ManagedInstallerRuntime;
    Result<RuntimeOutcome> run_with_trust(const std::filesystem::path &receiptPath,
                                         const std::filesystem::path &trustStorePath,
                                         const ReleaseTrustStore *providedTrust,
                                         const HostPlatform &host,
                                         std::string_view requiredChannel = {});
    ReleaseManifestSource &source_;
    DistributionArtifactFetcher &fetcher_;
    ArchiveExtractor &extractor_;
    InstallationActivator &activator_;
  };

  struct TargetSdkInstallOutcome
  {
    std::string componentId;
    TargetPlatform target;
    std::filesystem::path installationPath;
    bool alreadyInstalled{false};
  };

  // Installs exactly one signed target SDK into an immutable, versioned
  // component directory. It does not change the active host installation and
  // deliberately provides no CLI command or implicit target selection.
  class TargetSdkInstallRuntime
  {
  public:
    TargetSdkInstallRuntime(ReleaseManifestSource &source, DistributionArtifactFetcher &fetcher,
                            ArchiveExtractor &extractor)
        : source_(source), fetcher_(fetcher), extractor_(extractor) {}

    Result<TargetSdkInstallOutcome> install(const std::filesystem::path &componentRoot,
                                            const std::filesystem::path &trustStorePath,
                                            const TargetPlatform &target,
                                            const std::string &channel = "stable");

  private:
    ReleaseManifestSource &source_;
    DistributionArtifactFetcher &fetcher_;
    ArchiveExtractor &extractor_;
  };

  // Bounded gzip/TAR and release-profile ZIP decoding: 512 MiB input/expanded,
  // 256 MiB per file, 100000 tree nodes, 16 MiB aggregate path bytes, and
  // at most 1024 concatenated gzip members. ZIP64/encryption/data descriptors
  // and legacy non-ASCII filename encodings are explicitly unsupported.
  // Neither successful decoding nor the path convenience API authenticates
  // data; installation verifies the signature and digest before byte decoding.
  class SafeDistributionArchiveExtractor final : public ArchiveExtractor
  {
  public:
    Result<std::filesystem::path> extract(ArchiveFormat format, const std::filesystem::path &verifiedArchive,
                                          const std::filesystem::path &stagingDirectory) override;
    Result<std::filesystem::path> extract_verified_bytes(ArchiveFormat format, std::string_view verifiedBytes,
                                          const std::filesystem::path &stagingDirectory) override;
  };
  // Source compatibility for existing internal installer integrations.
  using SafeTarGzExtractor = SafeDistributionArchiveExtractor;
} // namespace vix::cli::distribution

#endif
