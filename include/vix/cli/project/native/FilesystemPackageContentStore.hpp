/** @file FilesystemPackageContentStore.hpp
 *  Durable storage for immutable P10O canonical package-content objects.
 */
#ifndef VIX_CLI_PROJECT_NATIVE_FILESYSTEM_PACKAGE_CONTENT_STORE_HPP
#define VIX_CLI_PROJECT_NATIVE_FILESYSTEM_PACKAGE_CONTENT_STORE_HPP

#include <filesystem>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <vix/cli/project/native/PackageContentDigest.hpp>

namespace vix::cli::project::native
{
  struct PackageContentFileObservation
  {
    std::uint64_t device{0};
    std::uint64_t inode{0};
    std::uint64_t mode{0};
    std::uint64_t size{0};
    std::int64_t modifiedSeconds{0};
    std::int64_t modifiedNanoseconds{0};
    std::int64_t changedSeconds{0};
    std::int64_t changedNanoseconds{0};
    friend bool operator==(const PackageContentFileObservation &,
      const PackageContentFileObservation &) = default;
  };

  struct PersistentPackageContentReadResult
  {
    std::optional<std::string> canonicalBytes;
    std::vector<PackageContentIssue> issues;
    // The strict parser verified this tree and its canonical bytes against the requested ID.
    std::optional<CanonicalPackageTree> verifiedTree{};
    std::optional<PackageContentFileObservation> observation{};
    [[nodiscard]] bool valid() const noexcept { return canonicalBytes.has_value() && issues.empty(); }
  };

  // The root is explicit; user-home or project-local location policy belongs
  // to a higher-level integration layer. Integrity assumes the root remains
  // inside the local OS/user trust boundary and does not defend against a
  // malicious process with equivalent filesystem permissions.
  class FilesystemPackageContentStore final : public PackageContentStore
  {
  public:
    class VerificationSession;
    explicit FilesystemPackageContentStore(std::filesystem::path root) : root_(std::move(root)) {}

    [[nodiscard]] PackageContentStoreResult inspect(const PackageContentId &id) const override;
    [[nodiscard]] PackageContentAdmissionResult admit(const VerifiedPackageContent &content) override;
    [[nodiscard]] PersistentPackageContentReadResult read_canonical_object(const PackageContentId &id) const;

  private:
    friend class VerificationSession;
    std::filesystem::path root_;
  };

  // One operation owns the verified trees and rechecks their filesystem
  // observations before reuse. Standalone store inspection remains complete.
  class FilesystemPackageContentStore::VerificationSession final : public PackageContentStore
  {
  public:
    struct ReadResult
    {
      const CanonicalPackageTree *tree{nullptr};
      std::vector<PackageContentIssue> issues;
      [[nodiscard]] bool valid() const noexcept { return tree != nullptr && issues.empty(); }
    };

    explicit VerificationSession(FilesystemPackageContentStore &store);
    ~VerificationSession() override;
    VerificationSession(const VerificationSession &) = delete;
    VerificationSession &operator=(const VerificationSession &) = delete;

    [[nodiscard]] PackageContentStoreResult inspect(const PackageContentId &id) const override;
    [[nodiscard]] PackageContentAdmissionResult admit(const VerifiedPackageContent &content) override;
    [[nodiscard]] ReadResult read_verified_tree(const PackageContentId &id) const;

  private:
    struct State;
    FilesystemPackageContentStore &store_;
    std::unique_ptr<State> state_;
  };
} // namespace vix::cli::project::native

#endif // VIX_CLI_PROJECT_NATIVE_FILESYSTEM_PACKAGE_CONTENT_STORE_HPP
