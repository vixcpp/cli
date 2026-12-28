/** @file Models.hpp
 *  Parser-independent semantic values for native projects and packages.
 */
#ifndef VIX_CLI_PROJECT_NATIVE_MODELS_HPP
#define VIX_CLI_PROJECT_NATIVE_MODELS_HPP

#include <vix/engine/NativeProject.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <utility>
#include <vector>

namespace vix::cli::project::native
{
  using vix::engine::native::CxxStandard;
  using vix::engine::native::CStandard;
  using vix::engine::native::NativeLanguage;
  using vix::engine::native::NativeOperatingSystem;
  using vix::engine::native::NativeArchitecture;
  using vix::engine::native::WorkspaceMember;
  using vix::engine::native::NativeFeature;
  using vix::engine::native::NativeFeatureTargetUse;
  using vix::engine::native::LocalTargetUse;
  using vix::engine::native::UsageVisibility;
  using vix::engine::native::TargetKind;
  enum class PackageSourceKind { registry, git };

  using vix::engine::native::Version;
  using vix::engine::native::ExactVersion;
  using vix::engine::native::CompatibleVersion;
  using vix::engine::native::VersionRequirement;
  using vix::engine::native::CommitRevision;
  using vix::engine::native::TagRevision;
  using vix::engine::native::BranchRevision;
  using vix::engine::native::GitRevisionRequirement;
  using vix::engine::native::RegistryPackageIdentity;
  using vix::engine::native::GitPackageIdentity;
  using vix::engine::native::PackageIdentity;
  using vix::engine::native::RegistryRequirement;
  using vix::engine::native::GitRequirement;
  using vix::engine::native::PackageRequirement;

  using vix::engine::native::IncludeRequirement;
  using vix::engine::native::CompileDefinitions;
  using vix::engine::native::InternalTargetUse;
  using vix::engine::native::PackageTargetUse;
  using vix::engine::native::SdkRequirement;
  using vix::engine::native::SystemRequirementKind;
  using vix::engine::native::SystemRequirement;
  using vix::engine::native::NativeWarningMode;
  using vix::engine::native::NativeCompileOptions;
  using vix::engine::native::NativeCompileRequirement;
  using vix::engine::native::NativeConfiguredHeader;
  using vix::engine::native::NativeTarget;
  using vix::engine::native::TestRegistration;
  using vix::engine::native::NativeTestKind;

  // Compatibility wrapper keeps frontend provider validation overloads apart
  // from Engine structural validation. All data lives in the common model.
  struct NativeProject : vix::engine::native::NativeProject
  {
    NativeProject() = default;
    explicit NativeProject(vix::engine::native::NativeProject value)
      : vix::engine::native::NativeProject(std::move(value)) {}
    NativeProject(std::int64_t version, std::string projectName,
                  std::optional<CxxStandard> standard,
                  std::vector<NativeTarget> projectTargets,
                  std::vector<TestRegistration> projectTests,
                  std::vector<PackageRequirement> requirements)
      : vix::engine::native::NativeProject{version, std::move(projectName), standard,
            std::move(projectTargets), std::move(projectTests), std::move(requirements)} {}
  };

  struct RegistryPackageContractIdentity
  {
    RegistryPackageIdentity identity;
    Version version;
  };

  struct GitPackageContractIdentity
  {
    // Git identity is supplied by verified lock/source context. The contract
    // asserts only its source kind; it does not repeat a repository locator.
  };

  using PackageContractIdentity = std::variant<RegistryPackageContractIdentity, GitPackageContractIdentity>;

  struct NativeVixIntegration { std::vector<std::string> includeRoots; };
  struct CMakeConfigIntegration { std::string configName; };
  using PackageIntegration = std::variant<NativeVixIntegration, CMakeConfigIntegration>;

  struct NativeExportMapping { std::string projectTarget; };
  struct CMakeExportMapping { std::string cmakeTarget; };
  struct PackageExport
  {
    std::string name;
    std::variant<NativeExportMapping, CMakeExportMapping> mapping;
  };

  struct PackageContract
  {
    struct Metadata
    {
      std::optional<std::string> description;
      std::optional<std::string> license;
      std::optional<std::string> repository;
      std::optional<std::string> homepage;
      std::vector<std::string> keywords;
    };
    std::int64_t format{1};
    PackageContractIdentity identity;
    Metadata metadata;
    std::vector<PackageRequirement> packages;
    PackageIntegration integration;
    std::vector<PackageExport> exports;
  };

  struct NormalizedDeclaredRegistry
  {
    RegistryPackageIdentity identity;
    VersionRequirement requirement;
  };
  struct NormalizedDeclaredGit
  {
    std::string normalizedRepository;
    bool repositoryRoot{true};
    GitRevisionRequirement revision;
  };
  struct LockRoot
  {
    std::string alias;
    std::variant<NormalizedDeclaredRegistry, NormalizedDeclaredGit> declared;
    std::string node;
  };

  struct LockDependency
  {
    std::string alias;
    std::string node;
  };
  struct RegistryLockNode
  {
    std::string id;
    RegistryPackageIdentity identity;
    Version version;
    std::string contentDigest;
    std::vector<LockDependency> dependencies;
  };
  struct GitLockNode
  {
    std::string id;
    std::string normalizedRepository;
    bool repositoryRoot{true};
    std::string commit;
    std::string contentDigest;
    std::vector<LockDependency> dependencies;
  };
  using LockNode = std::variant<RegistryLockNode, GitLockNode>;

  struct Lockfile
  {
    std::int64_t format{1};
    std::string rootRequirementsDigest;
    std::vector<LockRoot> roots;
    std::vector<LockNode> nodes;
  };
} // namespace vix::cli::project::native

#endif // VIX_CLI_PROJECT_NATIVE_MODELS_HPP
