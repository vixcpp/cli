#include <vix/cli/distribution/Runtime.hpp>
#include <vix/crypto/hex.hpp>
#include <vix/crypto/signature.hpp>
#include "DistributionTestDirectory.hpp"
#include <vix/cli/util/NativePathText.hpp>
#include <vix/engine/ObjectCache.hpp>
#include "../src/distribution/InstallationIntent.hpp"
#include "../src/distribution/InstallationOwnership.hpp"

#include <algorithm>
#include <array>
#include <barrier>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <zlib.h>

using namespace vix::cli::distribution;
namespace fs = std::filesystem;

namespace
{
  int run_installation_ownership_tests()
  {
    namespace d = vix::cli::distribution::detail;
    const auto require = [](bool condition, const char *message)
    { if (!condition) throw std::runtime_error(message); };
    const auto root = vix::cli::tests::DistributionTestDirectory{"ownership-model"};
    fs::create_directories(root.root / "payload/include");
    std::ofstream(root.root / "payload/include/value.hpp") << "value=41";
    const auto observation = d::observe_distribution_tree(root.root / "payload");
    require(observation.valid(), "ownership fixture could not be observed");
#ifdef _WIN32
    const std::string host = "x86_64-windows-msvc";
#else
    const std::string host = "x86_64-linux-gnu";
#endif
    const auto digest = digest_distribution_artifact("fixture archive");
    require(digest.valid(), "ownership fixture digest failed");
    d::InstallationOwnership owned{vix::cli::util::native_path_text(root.root), "2.4.0", host,
        *digest.value, observation.value->entries};
    const auto bytes = d::serialize_installation_ownership(owned);
    require(bytes.valid(), "observed content does not satisfy ownership model");
    const auto parsed = d::parse_installation_ownership(*bytes.value);
    require(parsed.valid() && *parsed.value == owned, "ownership model lost content or context on roundtrip");
    require(!d::parse_installation_ownership(*bytes.value + "\nunknown = true\n").valid(), "unknown ownership field accepted");
    require(!d::parse_installation_ownership("format = 2\n").valid(), "unknown ownership version accepted");
    require(!d::parse_installation_ownership("format = 1\nentries = [[\"x\", 1]]\n").valid(), "invalid ownership field type accepted");
    auto invalid = owned; invalid.entries.emplace("../escape", "directory");
    require(!d::serialize_installation_ownership(invalid).valid(), "escaping ownership path accepted");
    invalid = owned; invalid.entries.emplace("INCLUDE/value.hpp", invalid.entries.at("include/value.hpp"));
    require(!d::serialize_installation_ownership(invalid).valid(), "case-colliding or parentless ownership path accepted");
    invalid = owned; invalid.entries["include"] = "link:outside";
    require(!d::serialize_installation_ownership(invalid).valid(), "ownership traverses symbolic parent");
    invalid = owned; invalid.entries["include/value.hpp"] = "file:8:not-a-hash";
    require(!d::serialize_installation_ownership(invalid).valid(), "invalid content identity accepted");
    invalid = owned; invalid.archive.value = "not-a-digest";
    require(!d::serialize_installation_ownership(invalid).valid(), "invalid archive provenance accepted");
    invalid = owned; invalid.version = "../../user";
    require(!d::serialize_installation_ownership(invalid).valid(), "escaping ownership version accepted");
    invalid = owned; invalid.host = "unknown";
    require(!d::serialize_installation_ownership(invalid).valid(), "unknown ownership platform accepted");
    const std::string hash(64, 'a');
    require(d::valid_ownership_identity("file:0:" + hash, true) &&
        !d::valid_ownership_identity("file:00:" + hash, true) &&
        !d::valid_ownership_identity("file:268435457:" + hash, true) &&
        !d::valid_ownership_identity("file:0:" + hash + ":exec:2", false) &&
        !d::valid_ownership_identity("file:0:" + hash + ":exec:0", true),
        "ownership identity bounds or platform mode contract is incorrect");
    const auto receipt = serialize_install_receipt({1, "current", {2, 4, 0, {}}, *parse_host_platform(host).value,
        "stable", InstallKind::managed, {}, owned.root});
    require(receipt.valid(), "cannot prepare uninstall intent receipt");
    d::UninstallationIntent removal{owned.root, owned.root + "/bin/vix", *receipt.value, {"2.4.0"}};
    const auto removalBytes = d::serialize_uninstallation_intent(removal);
    const auto removalParsed = removalBytes.valid() ? d::parse_uninstallation_intent(*removalBytes.value) : decltype(d::parse_uninstallation_intent({})){};
    require(removalParsed.valid() && removalParsed.value->receipt == removal.receipt && removalParsed.value->versions == removal.versions,
        "uninstall intent did not preserve exact receipt or owned version list");
    require(!d::parse_uninstallation_intent(*removalBytes.value + "\nunknown = true\n").valid(),
        "uninstall intent accepted unknown fields");
    removal.versions.push_back("2.4.0");
    require(!d::serialize_uninstallation_intent(removal).valid(), "uninstall intent accepted duplicate versions");
    removal.versions = {"../user"};
    require(!d::serialize_uninstallation_intent(removal).valid(), "uninstall intent accepted an escaping version");
    std::cout << "Installation ownership strict model, observed content, platform conventions and malformed metadata PASS\n";
    return 0;
  }

  std::vector<std::uint8_t> hex_bytes(const std::string &text)
  {
    std::vector<std::uint8_t> output(text.size() / 2);
    for (std::size_t i = 0; i < output.size(); ++i)
    {
      const auto digit = [](char c) -> unsigned
      { return c <= '9' ? static_cast<unsigned>(c - '0') : static_cast<unsigned>(c - 'a' + 10); };
      output[i] = static_cast<std::uint8_t>((digit(text[i * 2]) << 4) | digit(text[i * 2 + 1]));
    }
    return output;
  }

  struct FakeSource final : ReleaseManifestSource
  {
    SignedReleaseManifest value;
    int calls{0};
    Result<SignedReleaseManifest> fetch(const std::string &) override
    {
      ++calls;
      return {value, {}};
    }
  };

  struct FakeFetcher final : DistributionArtifactFetcher
  {
    std::string bytes{"archive-bytes"};
    fs::path lastPath;
    int calls{0};
    Result<fs::path> fetch(const std::string &, const fs::path &path) override
    {
      ++calls;
      lastPath = path;
      std::error_code ec;
      fs::create_directories(path.parent_path(), ec);
      std::ofstream output(path, std::ios::binary | std::ios::trunc);
      output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      if (!output) return {{}, Error{ErrorCode::artifact_fetch_failed, "fake write failed"}};
      return {path, {}};
    }
  };

  struct FakeExtractor final : ArchiveExtractor
  {
    int calls{0};
    bool fail{false};
    bool omitRequiredStructure{false};
    bool executable{true};
    std::string receivedBytes;
    int pathCalls{0};
    std::function<void()> beforeVerifiedExtraction;
    std::function<void()> afterVerifiedExtraction;
    Result<fs::path> extract_verified_bytes(ArchiveFormat format, std::string_view bytes,
        const fs::path &staging) override
    {
      if (beforeVerifiedExtraction) beforeVerifiedExtraction();
      receivedBytes.assign(bytes);
      (void)format;
      const auto result = produce(staging);
      if (afterVerifiedExtraction) afterVerifiedExtraction();
      return result;
    }
    Result<fs::path> extract(ArchiveFormat, const fs::path &, const fs::path &staging) override
    {
      ++pathCalls;
      return produce(staging);
    }
    Result<fs::path> produce(const fs::path &staging)
    {
      ++calls;
      if (fail) return {{}, Error{ErrorCode::unsafe_archive, "injected unsafe archive"}};
      const auto root = staging / "distribution";
      std::error_code ec;
      if (!omitRequiredStructure)
      {
        fs::create_directories(root / "bin", ec);
        fs::create_directories(root / "share" / "vix", ec);
        fs::create_directories(root / "include", ec);
        fs::create_directories(root / "lib" / "cmake" / "Vix", ec);
        std::ofstream(root / "bin" / "vix", std::ios::binary) << "executable-not-run";
        if (executable)
          fs::permissions(root / "bin" / "vix",
                          fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec,
                          fs::perm_options::replace, ec);
        std::ofstream(root / "lib" / "cmake" / "Vix" / "VixConfig.cmake", std::ios::binary)
            << "# fake installed Vix package\n";
      }
      return {root, {}};
    }
  };

  struct FakeActivator final : InstallationActivator
  {
    std::optional<std::string> active{"2.3.0"};
    bool failActivation{false};
    bool mutateBeforeFailure{false};
    bool failRollback{false};
    int activations{0};
    int rollbacks{0};
    Result<std::optional<std::string>> current_version() override { return {active, {}}; }
    Result<Unit> activate(const std::string &version) override
    {
      ++activations;
      if (failActivation)
      {
        if (mutateBeforeFailure) active = version;
        return {{}, Error{ErrorCode::activation_failed, "injected"}};
      }
      active = version;
      return {Unit{}, {}};
    }
    Result<Unit> rollback(const std::optional<std::string> &version) override
    {
      ++rollbacks;
      if (failRollback) return {{}, Error{ErrorCode::rollback_failed, "injected"}};
      active = version;
      return {Unit{}, {}};
    }
  };

  struct FakeExposure final : ExecutableExposure
  {
    int calls{0};
    bool fail{false};
    fs::path received;
    Result<Unit> expose(const fs::path &, const fs::path &activeExecutable) override
    {
      ++calls;
      received = activeExecutable;
      if (fail) return {{}, Error{ErrorCode::executable_exposure_failed, "injected"}};
      return {Unit{}, {}};
    }
  };

  const std::string secretText =
      "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60"
      "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
  const std::vector<std::uint8_t> secret = hex_bytes(secretText);
  const std::vector<std::uint8_t> publicKey =
      hex_bytes("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a");

  SignedReleaseManifest signed_fixture(const std::string &archiveBytes, const std::string &generation = "current",
                                       std::optional<ReleaseComponent> component = std::nullopt,
                                       vix::cli::project::native::Version releaseVersion = {2, 4, 0, {}},
                                       const std::string &hostName = "x86_64-linux-gnu")
  {
    const auto host = parse_host_platform(hostName);
    const auto digest = digest_distribution_artifact(archiveBytes);
    assert(host.valid() && digest.valid());
    ReleaseManifest manifest;
    manifest.generation = generation;
    manifest.version = std::move(releaseVersion);
    manifest.channel = "stable";
    manifest.sequence = 8;
    manifest.artifacts.push_back({"host-linux", *host.value, "https://releases.invalid/vix.tar.gz",
                                  ArchiveFormat::tar_gz, *digest.value,
                                  static_cast<std::uint64_t>(archiveBytes.size())});
    if (component)
      manifest.components.push_back(std::move(*component));
    const auto encoded = serialize_release_manifest(manifest);
    const auto payload = release_signing_payload(manifest);
    assert(encoded.valid() && payload.valid());
    std::array<std::uint8_t, 64> signature{};
    const auto message = std::span<const std::uint8_t>{
        reinterpret_cast<const std::uint8_t *>(payload.value->data()), payload.value->size()};
    assert(vix::crypto::sign(vix::crypto::SignatureAlg::ed25519, secret, message, signature));
    return { *encoded.value, SignatureEnvelope{"ed25519", "runtime-test", vix::crypto::hex_lower(signature)} };
  }

  fs::path make_root(const std::string &label)
  {
    // Each operation claims a directory atomically; another configuration's
    // fixture is never deleted. Keep ownership through the complete test run.
    static std::vector<std::unique_ptr<vix::cli::tests::DistributionTestDirectory>> directories;
    static std::mutex mutex;
    auto directory = std::make_unique<vix::cli::tests::DistributionTestDirectory>(label);
    const auto root = directory->root;
    fs::create_directories(root / "versions" / "2.3.0");
    std::lock_guard lock(mutex);
    directories.push_back(std::move(directory));
    return root;
  }

  fs::path write_receipt(const fs::path &root, InstallKind kind = InstallKind::managed,
                         const std::string &generation = "current")
  {
    const auto host = parse_host_platform("x86_64-linux-gnu");
    assert(host.valid());
    InstallReceipt receipt{1,    generation, {2, 3, 0, {}},        *host.value, "stable",
                           kind, {},         root.generic_string()};
    if (kind == InstallKind::external) receipt.externalOwner = "test-manager";
    const auto bytes = serialize_install_receipt(receipt);
    assert(bytes.valid());
    const auto path = root / "install.toml";
    std::ofstream(path, std::ios::binary) << *bytes.value;
    return path;
  }

  fs::path write_trust(const fs::path &root)
  {
    const auto path = root / "releases.toml";
    std::ofstream output(path, std::ios::binary);
    output << "format = 1\n\n[[trusted-key]]\nkey-id = \"runtime-test\"\nalgorithm = \"ed25519\"\npublic-key = \""
           << vix::crypto::hex_lower(publicKey) << "\"\n";
    return path;
  }

  ReleaseTrustStore trusted_release_store(const fs::path &root)
  {
    const auto loaded = load_release_trust_store(write_trust(root));
    assert(loaded.valid());
    return *loaded.value;
  }

  int run_verified_archive_input_tests()
  {
    const auto host = parse_host_platform("x86_64-linux-gnu");
    if (!host.valid()) throw std::runtime_error("cannot prepare verified-input host fixture");
    for (const std::string operation : {"install", "upgrade", "target"})
    {
      const auto root = make_root("verified-byte-input-" + operation);
      const std::string payload{"archive\0bytes", 13};
      FakeSource source;
      source.value = signed_fixture(payload);
      FakeFetcher fetcher;
      fetcher.bytes = payload;
      FakeExtractor extractor;
      extractor.beforeVerifiedExtraction = [&]
      {
        if (fetcher.lastPath.empty()) throw std::runtime_error("download path was not observed");
        std::ofstream output(fetcher.lastPath, std::ios::binary | std::ios::trunc);
        output << "replaced-after-authentication";
        if (!output) throw std::runtime_error("cannot replace downloaded fixture bytes");
      };
      if (operation == "install")
      {
        FakeActivator activator;
        activator.active.reset();
        FakeExposure exposure;
        ManagedInstallerRuntime runtime{source, fetcher, extractor, activator, exposure};
        const auto result = runtime.install(root, trusted_release_store(root), root / "exposed" / "vix", *host.value);
        if (!result.valid()) throw std::runtime_error(result.error->message);
      }
      else if (operation == "upgrade")
      {
        const auto receipt = write_receipt(root), trust = write_trust(root);
        FakeActivator activator;
        UpgradeRuntime runtime{source, fetcher, extractor, activator};
        const auto result = runtime.run(receipt, trust, *host.value);
        if (!result.valid()) throw std::runtime_error(result.error->message);
      }
      else
      {
        const auto target = parse_target_platform("wasm32-wasip2");
        const auto digest = digest_distribution_artifact(payload);
        if (!target.valid() || !digest.valid()) throw std::runtime_error("cannot prepare verified target fixture");
        source.value = signed_fixture(payload, "current", ReleaseComponent{"verified-sdk", ComponentKind::target_sdk,
            {}, *target.value, "https://releases.invalid/sdk.tar.gz", ArchiveFormat::tar_gz, *digest.value,
            payload.size(), std::string{"target-sdks"}});
        TargetSdkInstallRuntime runtime{source, fetcher, extractor};
        const auto result = runtime.install(root / "components", write_trust(root), *target.value);
        if (!result.valid()) throw std::runtime_error(result.error->message);
      }
      if (extractor.calls != 1 || extractor.pathCalls != 0 || extractor.receivedBytes != payload)
        throw std::runtime_error("installation reopened or changed the authenticated byte input");
    }
    return 0;
  }

  void optional_component_does_not_change_host_upgrade(const std::string &label, ReleaseComponent component)
  {
    constexpr const char *archiveBytes = "archive-bytes";
    const auto root = make_root(label);
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes, "current", std::move(component));
    FakeFetcher fetcher;
    FakeExtractor extractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *parse_host_platform("x86_64-linux-gnu").value);
    assert(result.valid() && result.value->kind == RuntimeOutcomeKind::upgraded);
    assert(source.calls == 1 && fetcher.calls == 1 && extractor.calls == 1);
    assert(extractor.receivedBytes == archiveBytes);
    assert(activator.activations == 1 && activator.active == std::optional<std::string>{"2.4.0"});
    assert(!fs::exists(root / "target-sdks"));
  }

  fs::path write_minimal_distribution_archive(const fs::path &path)
  {
    std::string tar;
    const auto appendFile =
        [&](const std::string &name, const std::string &body, const char *modeText)
    {
      std::array<char, 512> header{};
      std::copy(name.begin(), name.end(), header.begin());
      std::copy_n(modeText, 7, header.begin() + 100);
      const int size =
          std::snprintf(header.data() + 124, 12, "%011o", static_cast<unsigned>(body.size()));
      assert(size == 11);
      std::fill(header.begin() + 148, header.begin() + 156, ' ');
      header[156] = '0';
      std::copy_n("ustar\0", 6, header.begin() + 257);
      unsigned checksum = 0;
      for (const auto byte : header)
        checksum += static_cast<unsigned char>(byte);
      const int checksumSize = std::snprintf(header.data() + 148, 7, "%06o", checksum);
      assert(checksumSize == 6);
      header[154] = '\0';
      header[155] = ' ';
      tar.append(header.data(), header.size());
      tar += body;
      tar.resize((tar.size() + 511) / 512 * 512, '\0');
    };
    appendFile("bin/vix", "fixture executable contents", "0000755");
    appendFile("share/vix/distribution/source.toml", "format = 1\n", "0000644");
    tar.resize(tar.size() + 1024, '\0');
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    gzFile output = gzopen(path.string().c_str(), "wb");
    assert(output);
    const int count = gzwrite(output, tar.data(), static_cast<unsigned>(tar.size()));
    assert(count == static_cast<int>(tar.size()));
    assert(gzclose(output) == Z_OK);
    return path;
  }

  void unsupported_component_keeps_host_upgrade_fail_closed(const std::string &label, ReleaseComponent component)
  {
    constexpr const char *archiveBytes = "archive-bytes";
    const auto root = make_root(label);
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes, "current", std::move(component));
    FakeFetcher fetcher;
    FakeExtractor extractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *parse_host_platform("x86_64-linux-gnu").value);
    assert(!result.valid() && result.error->code == ErrorCode::unsupported_components);
    assert(source.calls == 1 && fetcher.calls == 0 && extractor.calls == 0);
    assert(activator.activations == 0 && activator.active == std::optional<std::string>{"2.3.0"});
  }

  fs::path write_tar_gz(const fs::path &path, const std::string &name,
                        char type = '0', const std::string &link = {}, const std::string &body = {})
  {
    std::array<char, 512> header{};
    assert(name.size() < 100 && link.size() < 100);
    std::copy(name.begin(), name.end(), header.begin());
    std::copy_n("0000644", 7, header.begin() + 100);
    const auto size = std::snprintf(header.data() + 124, 12, "%011o", static_cast<unsigned>(body.size()));
    assert(size == 11);
    std::fill(header.begin() + 148, header.begin() + 156, ' ');
    header[156] = type;
    std::copy(link.begin(), link.end(), header.begin() + 157);
    std::copy_n("ustar\0", 6, header.begin() + 257);
    unsigned checksum = 0;
    for (const auto byte : header) checksum += static_cast<unsigned char>(byte);
    const auto checksumSize = std::snprintf(header.data() + 148, 7, "%06o", checksum);
    assert(checksumSize == 6);
    header[154] = '\0';
    header[155] = ' ';
    std::string bytes(header.data(), header.size());
    bytes += body;
    bytes.resize(512 + ((body.size() + 511) / 512) * 512, '\0');
    bytes.resize(bytes.size() + 1024, '\0');
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    gzFile output = gzopen(path.string().c_str(), "wb");
    assert(output);
    const int written = gzwrite(output, bytes.data(), static_cast<unsigned>(bytes.size()));
    assert(written == static_cast<int>(bytes.size()));
    assert(gzclose(output) == Z_OK);
    return path;
  }

#if !defined(_WIN32)
  int run_managed_uninstallation_tests()
  {
    const auto require = [](bool condition, const char *message)
    { if (!condition) throw std::runtime_error(message); };
    const auto host = detect_host_platform();
    require(host.valid(), "cannot observe native uninstall fixture host");
    for (const auto *scenario : {"normal", "unknown-file", "modified-file", "missing-inventory", "corrupt-inventory",
        "foreign-exposure", "external-receipt", "concurrent", "pending", "partial", "removed-version", "removed-receipt"})
    {
      const std::string_view kind{scenario};
      const auto parent = make_root(std::string{"uninstall-"} + scenario);
      const auto home = parent / "managed", executable = parent / "bin/vix";
      fs::create_directories(parent / "bin");
      fs::permissions(parent / "bin", fs::perms::owner_all, fs::perm_options::replace);
      const auto archive = write_minimal_distribution_archive(parent / "fixture.tar.gz");
      std::ifstream archiveInput(archive, std::ios::binary);
      const std::string archiveBytes{std::istreambuf_iterator<char>{archiveInput}, {}};
      const auto trust = trusted_release_store(parent);
      FakeSource source; source.value = signed_fixture(archiveBytes, "current", {}, {2, 4, 0, {}}, host.value->canonical());
      FakeFetcher fetcher; fetcher.bytes = archiveBytes;
      SafeDistributionArchiveExtractor extractor;
      ManagedInstallationActivator activator{home};
      ManagedExecutableExposure exposure{executable};
      ManagedInstallerRuntime installer{source, fetcher, extractor, activator, exposure};
      const auto installed = installer.install(home, trust, executable, *host.value);
      require(installed.valid(), "cannot prepare authenticated real-extractor managed uninstall fixture");
      fs::create_directories(home / "versions/2.3.0");
      std::ofstream(home / "versions/2.3.0/legacy-data") << "preserve old version without ownership";
      fs::create_directories(home / "packages");
      std::ofstream(home / "packages/user-content") << "preserve shared content";
      std::ofstream(parent / "bin/vix.before-vix-managed") << "preserve unmanaged backup";
      std::ofstream(home / "user-path.toml") << "unrelated POSIX user content";
      const auto binary = home / "versions/2.4.0/bin/vix";
      const auto ledger = home / "ownership/2.4.0.toml";
      if (kind == "unknown-file") std::ofstream(home / "versions/2.4.0/user-file") << "preserve";
      if (kind == "modified-file")
      {
        const auto time = fs::last_write_time(binary);
        // Authenticated extraction intentionally publishes read-only files.
        // Model an actual user modification rather than a failed silent write.
        fs::permissions(binary, fs::perms::owner_write, fs::perm_options::add);
        std::ofstream output(binary); output << "changed executable contents"; output.close();
        require(output.good() && fs::file_size(binary) == 27, "modified-content fixture was not written with the intended identical size");
        fs::last_write_time(binary, time);
      }
      if (kind == "missing-inventory") fs::remove(ledger);
      if (kind == "corrupt-inventory") std::ofstream(ledger) << "format=2";
      if (kind == "foreign-exposure")
      { fs::remove(executable); fs::create_symlink(parent / "bin/vix.before-vix-managed", executable); }
      if (kind == "external-receipt")
      {
        std::ifstream input(home / "install.toml");
        const auto receipt = parse_install_receipt(std::string{std::istreambuf_iterator<char>{input}, {}});
        require(receipt.valid(), "cannot parse fixture receipt");
        auto external = *receipt.value; external.installKind = InstallKind::external; external.externalOwner = "fixture-manager";
        const auto bytes = serialize_install_receipt(external);
        require(bytes.valid(), "cannot serialize externally managed fixture");
        std::ofstream(home / "install.toml") << *bytes.value;
      }
      if (kind == "pending" || kind == "partial" || kind == "removed-version" || kind == "removed-receipt")
      {
        std::ifstream input(home / "install.toml");
        const std::string receipt{std::istreambuf_iterator<char>{input}, {}};
        const auto intent = detail::serialize_uninstallation_intent({vix::cli::util::native_path_text(home),
            vix::cli::util::native_path_text(executable), receipt, {"2.4.0"}});
        require(intent.valid(), "cannot prepare interrupted uninstall intent");
        std::ofstream(home / "uninstall.pending.toml") << *intent.value;
        const auto blocked = installer.install(home, trust, executable, *host.value);
        require(!blocked.valid() && blocked.error->message.find("uninstallation is pending") != std::string::npos,
            "installer crossed an in-progress removal transaction");
        if (kind != "pending")
        {
          fs::remove(executable);
          require(activator.rollback({}).valid(), "cannot prepare interrupted deactivation");
          fs::remove(binary);
          if (kind != "partial") fs::remove_all(home / "versions/2.4.0"); // Fixture-owned state replay only.
          if (kind == "removed-receipt") { fs::remove(ledger); fs::remove(home / "install.toml"); }
        }
      }
      const bool refused = kind == "unknown-file" || kind == "modified-file" || kind == "missing-inventory" ||
          kind == "corrupt-inventory" || kind == "foreign-exposure" || kind == "external-receipt";
      if (kind == "concurrent")
      {
        std::array<Result<ManagedUninstallationOutcome>, 2> results;
        std::barrier start{3};
        std::thread first{[&] { start.arrive_and_wait(); results[0] = uninstall_managed_distribution(home, executable, *host.value); }};
        std::thread second{[&] { start.arrive_and_wait(); results[1] = uninstall_managed_distribution(home, executable, *host.value); }};
        start.arrive_and_wait(); first.join(); second.join();
        require(results[0].valid() && results[1].valid() && results[0].value->alreadyAbsent != results[1].value->alreadyAbsent,
            "concurrent managed removals did not serialize or performed duplicate removal");
      }
      else
      {
        const auto removed = uninstall_managed_distribution(home, executable, *host.value);
        if (refused)
        {
          if (removed.valid() || !fs::is_regular_file(binary) || !fs::exists(executable) || fs::exists(home / "uninstall.pending.toml"))
            throw std::runtime_error(std::string{"unsafe managed removal scenario "} + scenario +
                ": valid=" + std::to_string(removed.valid()) + ", binary=" + std::to_string(fs::is_regular_file(binary)) +
                ", executable=" + std::to_string(fs::exists(executable)) + ", pending=" + std::to_string(fs::exists(home / "uninstall.pending.toml")) +
                (removed.error ? ": " + removed.error->message : ""));
          continue;
        }
        if (!removed.valid()) throw std::runtime_error(std::string{"managed removal scenario "} + scenario + ": " + removed.error->message);
        require(removed.value->removedVersions == std::vector<std::string>{"2.4.0"} &&
            removed.value->preservedVersions == std::vector<std::string>{"2.3.0"} && removed.value->unmanagedRecoveryExecutable,
            "managed removal did not report preserved versions or unmanaged recovery content");
      }
      require(!fs::exists(home / "versions/2.4.0") && !fs::exists(home / "install.toml") &&
          !fs::exists(home / "uninstall.pending.toml") && !fs::is_symlink(executable) &&
          fs::is_regular_file(home / "versions/2.3.0/legacy-data") && fs::is_regular_file(home / "packages/user-content") &&
          fs::is_regular_file(home / "user-path.toml") && fs::is_regular_file(parent / "bin/vix.before-vix-managed"),
          "managed removal left an active artifact or removed unowned content");
      const auto repeated = uninstall_managed_distribution(home, executable, *host.value);
      require(repeated.valid() && repeated.value->alreadyAbsent, "completed removal is not idempotent");
      if (kind == "normal")
      {
        const auto reinstalled = installer.install(home, trust, executable, *host.value);
        require(reinstalled.valid() && fs::is_regular_file(executable) && fs::exists(home / "install.toml"),
            "a completed uninstall prevented a fresh authenticated installation");
      }
    }
    std::cout << "Authenticated managed uninstall, preservation, refusal, recovery-state replay and concurrency PASS\n";
    return 0;
  }

  int run_installer_transaction_tests()
  {
    const auto require = [](bool condition, const char *message)
    { if (!condition) throw std::runtime_error(message); };
    const auto host = parse_host_platform("x86_64-linux-gnu");
    require(host.valid(), "cannot prepare installer host fixture");
    constexpr auto payload = "archive-bytes";
    {
      const auto root = make_root("installer-replacement");
      const auto trust = trusted_release_store(root);
      FakeSource source; source.value = signed_fixture(payload);
      FakeFetcher fetcher; FakeExtractor extractor; FakeActivator activator; FakeExposure exposure;
      activator.active.reset();
      ManagedInstallerRuntime installer{source, fetcher, extractor, activator, exposure};
      const auto path = root / "bin/vix";
      const auto first = installer.install(root, trust, path, *host.value);
      require(first.valid() && first.value->version == "2.4.0", "first managed installation failed");
      const auto loadOwnership = [&](std::string_view version) {
        std::ifstream input(root / "ownership" / (std::string{version} + ".toml"), std::ios::binary);
        return detail::parse_installation_ownership(std::string{std::istreambuf_iterator<char>{input}, {}});
      };
      const auto firstOwnership = loadOwnership("2.4.0");
      require(firstOwnership.valid() && firstOwnership.value->root == vix::cli::util::native_path_text(root) &&
          firstOwnership.value->version == "2.4.0" && firstOwnership.value->entries.contains("bin/vix"),
          "first installation did not publish authenticated deletion ownership");
      const auto again = installer.install(root, trust, path, *host.value);
      require(again.valid() && again.value->version == "2.4.0" && fetcher.calls == 1 && extractor.calls == 1 &&
          activator.activations == 1, "reinstalling the signed current version repeated work");
      // A previous process can have promoted the complete next version before
      // activation. A new verified extraction must prove equality before reuse.
      const auto promoted = extractor.produce(root / "orphan-preparation");
      require(promoted.valid(), "cannot prepare orphan version fixture");
      fs::rename(*promoted.value, root / "versions/2.5.0");
      source.value = signed_fixture(payload, "current", {}, {2, 5, 0, {}});
      const auto replaced = installer.install(root, trust, path, *host.value);
      require(replaced.valid() && replaced.value->version == "2.5.0" && activator.active == "2.5.0" &&
          fs::is_regular_file(root / "versions/2.4.0/bin/vix") && fs::is_regular_file(root / "versions/2.5.0/bin/vix"),
          "official installer did not safely replace the existing managed version");
      const auto replacedOwnership = loadOwnership("2.5.0");
      require(replacedOwnership.valid() && replacedOwnership.value->version == "2.5.0" && loadOwnership("2.4.0").valid(),
          "replacement lost old ownership or did not publish new authenticated ownership");
      source.value = signed_fixture(payload, "current", {}, {2, 6, 0, {}});
      fetcher.bytes = "changed untrusted download";
      const auto corrupt = installer.install(root, trust, path, *host.value);
      require(!corrupt.valid() && corrupt.error->code == ErrorCode::artifact_digest_mismatch &&
          activator.active == "2.5.0" && !fs::exists(root / "versions/2.6.0"),
          "failed replacement damaged or certified a working installation");
      fetcher.bytes = payload;
      const auto recovered = installer.install(root, trust, path, *host.value);
      require(recovered.valid() && recovered.value->version == "2.6.0", "replacement did not recover after corrupt input");
      const auto count = source.calls;
      const auto channel = installer.install(root, trust, path, *host.value, "beta");
      require(!channel.valid() && channel.error->code == ErrorCode::channel_mismatch && source.calls == count,
          "installer silently changed the selected release channel");
      const auto invalid = installer.install(fs::path{"relative-install"}, trust, path, *host.value);
      require(!invalid.valid() && invalid.error->code == ErrorCode::invalid_value && source.calls == count,
          "relative installation root was interpreted using the process working directory");
      auto nul = root.native(); nul.push_back(0); nul += fs::path{"hidden"}.native();
      const auto nulRoot = installer.install(fs::path{nul}, trust, path, *host.value);
      require(!nulRoot.valid() && nulRoot.error->code == ErrorCode::invalid_value && source.calls == count,
          "embedded NUL in an installation locator reached filesystem operations");
    }
    {
      const auto root = make_root("installer-initial-version-reuse");
      const auto trust = trusted_release_store(root);
      FakeSource source; source.value = signed_fixture(payload);
      FakeFetcher fetcher; FakeExtractor extractor; FakeActivator activator; FakeExposure exposure;
      activator.active.reset();
      const auto ready = extractor.produce(root / "prepare");
      require(ready.valid(), "cannot prepare initial promoted version fixture");
      fs::create_directory(root / "versions");
      fs::rename(*ready.value, root / "versions/2.4.0");
      const auto binary = root / "versions/2.4.0/bin/vix";
      vix::engine::InputFingerprintSession observations;
      const auto before = observations.file_observation_identity(binary, false);
      require(before.has_value(), "cannot witness an existing immutable version");
      ManagedInstallerRuntime installer{source, fetcher, extractor, activator, exposure};
      exposure.fail = true;
      const auto failed = installer.install(root, trust, root / "bin/vix", *host.value);
      require(!failed.valid() && failed.error->code == ErrorCode::executable_exposure_failed &&
          fs::is_regular_file(binary) && !activator.active && !fs::exists(root / "install.toml") &&
          observations.file_observation_identity(binary, false) == before,
          "failed first installation deleted or changed a verified pre-existing version");
      exposure.fail = false;
      require(installer.install(root, trust, root / "bin/vix", *host.value).valid() &&
          observations.file_observation_identity(binary, false) == before,
          "first installation could not safely reuse the previous process's version");
    }
    {
      const auto root = make_root("installer-external-owner");
      const auto trust = trusted_release_store(root);
      write_receipt(root, InstallKind::external);
      FakeSource source; FakeFetcher fetcher; FakeExtractor extractor; FakeActivator activator; FakeExposure exposure;
      ManagedInstallerRuntime installer{source, fetcher, extractor, activator, exposure};
      const auto rejected = installer.install(root, trust, root / "bin/vix", *host.value);
      require(!rejected.valid() && rejected.error->code == ErrorCode::externally_managed &&
          source.calls == 0 && fetcher.calls == 0 && exposure.calls == 0 && activator.activations == 0,
          "official installer overwrote or downloaded over an externally managed installation");
    }
    for (const auto *failure : {"activation", "exposure", "receipt"})
    {
      const auto root = make_root(std::string{"installer-failure-"} + failure);
      const auto trust = trusted_release_store(root);
      FakeSource source; source.value = signed_fixture(payload);
      FakeFetcher fetcher; FakeExtractor extractor; FakeActivator activator; FakeExposure exposure;
      activator.active.reset();
      const std::string_view kind{failure};
      activator.failActivation = kind == "activation";
      activator.mutateBeforeFailure = true;
      exposure.fail = kind == "exposure";
      const auto outside = make_root("receipt-failure-outside") / "preserved";
      if (kind == "receipt")
      {
        std::ofstream(outside) << "leave intact";
        // Inject at publication, after preflight has retired an interrupted
        // ordinary temporary. A hostile alias must never be opened for output.
        extractor.beforeVerifiedExtraction = [&] { fs::create_symlink(outside, root / "install.toml.next"); };
      }
      ManagedInstallerRuntime installer{source, fetcher, extractor, activator, exposure};
      const auto result = installer.install(root, trust, root / "bin/vix", *host.value);
      const auto expected = kind == "exposure" ? ErrorCode::executable_exposure_failed : ErrorCode::activation_failed;
      require(!result.valid() && result.error->code == expected && activator.rollbacks == 1 && !activator.active &&
          !fs::exists(root / "install.toml") && !fs::exists(root / "versions/2.4.0"),
          "failed first installation left a certified or active partial version");
      if (kind == "receipt")
      {
        std::ifstream input(outside); std::string text; std::getline(input, text);
        require(text == "leave intact", "receipt publication followed a pre-existing staging symlink");
        fs::remove(root / "install.toml.next");
      }
      activator.failActivation = false; exposure.fail = false;
      extractor.beforeVerifiedExtraction = {};
      require(installer.install(root, trust, root / "bin/vix", *host.value).valid(),
          "first installation did not recover after a deterministic failure");
    }
    {
      const auto root = make_root("installer-pinned-recovery");
      const auto trust = trusted_release_store(root);
      FakeSource source; source.value = signed_fixture(payload);
      FakeFetcher fetcher; FakeExtractor extractor; FakeActivator activator; FakeExposure exposure;
      activator.active.reset(); exposure.fail = true;
      ManagedInstallerRuntime installer{source, fetcher, extractor, activator, exposure};
      require(!installer.install(root, trust, root / "bin/vix", *host.value).valid() &&
          fs::is_regular_file(root / "install.pending.toml"), "failed first installation lost its signed recovery candidate");
      source.value = signed_fixture(payload, "current", {}, {2, 5, 0, {}});
      exposure.fail = false;
      const auto recovered = installer.install(root, trust, root / "bin/vix", *host.value);
      require(recovered.valid() && recovered.value->version == "2.4.0" && source.calls == 1 &&
          !fs::exists(root / "install.pending.toml"), "recovery silently switched to a different release or retained its intent");
      const auto latest = installer.install(root, trust, root / "bin/vix", *host.value);
      require(latest.valid() && latest.value->version == "2.5.0", "completed recovery prevented a later managed replacement");
    }
    {
      const auto root = make_root("installer-invalid-intent");
      const auto trust = trusted_release_store(root);
      FakeSource source; source.value = signed_fixture(payload);
      FakeFetcher fetcher; FakeExtractor extractor; FakeActivator activator; FakeExposure exposure;
      activator.active.reset();
      auto candidate = source.value;
      candidate.signature.signature[0] = candidate.signature.signature[0] == '0' ? '1' : '0';
      const auto intent = detail::serialize_installation_intent({vix::cli::util::native_path_text(root),
          vix::cli::util::native_path_text(root / "bin/vix"), host.value->canonical(), "stable", candidate});
      require(intent.valid(), "cannot prepare signed intent corruption fixture");
      std::ofstream(root / "install.pending.toml", std::ios::binary) << *intent.value;
      fs::create_directories(root / "staging/2.4.0");
      std::ofstream(root / "staging/2.4.0/preserved") << "partial";
      ManagedInstallerRuntime installer{source, fetcher, extractor, activator, exposure};
      const auto rejected = installer.install(root, trust, root / "bin/vix", *host.value);
      require(!rejected.valid() && rejected.error->code == ErrorCode::invalid_signature && fetcher.calls == 0 &&
          fs::is_regular_file(root / "staging/2.4.0/preserved"), "an invalid recovery signature authorized staging deletion or installation");
      require(!detail::parse_installation_intent(*intent.value + "\nunknown = true\n").valid(),
          "unknown pending installation fields were silently admitted");
      require(!detail::parse_installation_intent("format = 9\n").valid(), "unknown intent version was admitted");
    }
    {
      const auto root = make_root("installer-interrupted-receipt-retirement");
      const auto trust = trusted_release_store(root);
      FakeSource source; source.value = signed_fixture(payload);
      FakeFetcher fetcher; FakeExtractor extractor; FakeActivator activator; FakeExposure exposure;
      activator.active.reset(); exposure.fail = true;
      ManagedInstallerRuntime installer{source, fetcher, extractor, activator, exposure};
      require(!installer.install(root, trust, root / "bin/vix", *host.value).valid(),
          "cannot prepare interrupted first-install candidate");
      // Persist the state left when receipt retirement cannot complete. It is
      // not an installed success: current is absent and the candidate intent
      // still requires fresh archive authentication on a new transaction.
      const InstallReceipt receipt{1, "current", {2, 4, 0, {}}, *host.value, "stable",
          InstallKind::managed, {}, vix::cli::util::native_path_text(root)};
      const auto encoded = serialize_install_receipt(receipt);
      require(encoded.valid(), "cannot prepare interrupted receipt fixture");
      std::ofstream(root / "install.toml", std::ios::binary) << *encoded.value;
      source.value = signed_fixture(payload, "current", {}, {2, 5, 0, {}});
      exposure.fail = false;
      const auto recovered = installer.install(root, trust, root / "bin/vix", *host.value);
      require(recovered.valid() && recovered.value->version == "2.4.0" && source.calls == 1 &&
          activator.active == "2.4.0" && !fs::exists(root / "install.pending.toml"),
          "an interrupted receipt forced upgrade, lost the pinned candidate or prevented recovery");
    }
    {
      const auto root = make_root("installer-concurrent");
      const auto trust = trusted_release_store(root);
      FakeSource source; source.value = signed_fixture(payload);
      FakeFetcher fetcher; FakeExtractor extractor; FakeActivator activator; FakeExposure exposure;
      activator.active.reset();
      std::array<Result<BootstrapOutcome>, 2> results;
      std::array<std::exception_ptr, 2> errors;
      std::barrier start{3};
      const auto run = [&](unsigned index)
      {
        start.arrive_and_wait();
        try
        {
          ManagedInstallerRuntime installer{source, fetcher, extractor, activator, exposure};
          results[index] = installer.install(root, trust, root / "bin/vix", *host.value);
        }
        catch (...) { errors[index] = std::current_exception(); }
      };
      std::thread first{run, 0}, second{run, 1};
      start.arrive_and_wait(); first.join(); second.join();
      for (const auto &error : errors) if (error) std::rethrow_exception(error);
      require(results[0].valid() && results[1].valid() && fetcher.calls == 1 && extractor.calls == 1 &&
          activator.activations == 1, "concurrent first installers duplicated or raced the publication transaction");
    }
    return 0;
  }

  int run_interrupted_install_worker(const fs::path &root, std::string_view checkpoint)
  {
    const bool migration = checkpoint.starts_with("migration:");
    if (migration) checkpoint.remove_prefix(10);
    const auto stop = [&](std::string_view point)
    {
      if (checkpoint != point) return;
      { std::ofstream ready(root / "checkpoint", std::ios::binary); ready << point; ready.flush();
        if (!ready) throw std::runtime_error("cannot publish interruption barrier"); }
      for (;;) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    };
    struct Activator final : InstallationActivator
    {
      ManagedInstallationActivator actual;
      std::function<void(std::string_view)> stop;
      Activator(const fs::path &path, std::function<void(std::string_view)> callback)
          : actual(path), stop(std::move(callback)) {}
      Result<std::optional<std::string>> current_version() override { return actual.current_version(); }
      Result<Unit> activate(const std::string &version) override
      {
        stop("promoted");
        const auto result = actual.activate(version);
        if (result.valid()) stop("activated");
        return result;
      }
      Result<Unit> rollback(const std::optional<std::string> &version) override { return actual.rollback(version); }
    };
    struct Exposure final : ExecutableExposure
    {
      ManagedExecutableExposure actual;
      std::function<void(std::string_view)> stop;
      Exposure(const fs::path &path, std::function<void(std::string_view)> callback,
          std::optional<UnmanagedExecutableObservation> approval)
          : actual(path, std::move(approval)), stop(std::move(callback)) {}
      Result<Unit> expose(const fs::path &path, const fs::path &executable) override
      {
        stop("receipt");
        const auto result = actual.expose(path, executable);
        if (result.valid()) stop("exposed");
        return result;
      }
    };
    const auto home = root / "installation";
    std::optional<UnmanagedExecutableObservation> approval;
    if (migration)
    {
      const auto legacy = root / "legacy/bin/vix";
      fs::create_directories(legacy.parent_path()); fs::create_directories(root / "bin");
      fs::permissions(root / "bin", fs::perms::owner_all);
      if (!fs::exists(legacy))
      {
        std::ofstream previous(legacy, std::ios::binary); previous << "legacy fixture contents"; previous.close();
        if (!previous.good()) throw std::runtime_error("cannot prepare isolated unmanaged source");
        fs::permissions(legacy, fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);
      }
      const auto entry = root / "bin/vix";
      if (!fs::exists(entry)) fs::create_symlink(fs::relative(legacy, entry.parent_path()), entry);
      if (fs::read_symlink(entry) != home / "current/bin/vix")
      {
        const auto observed = inspect_unmanaged_executable(entry);
        if (!observed.valid()) throw std::runtime_error(observed.error->message);
        approval = *observed.value; // Explicit fixture approval, never a frontend policy bypass.
      }
    }
    struct Extractor final : ArchiveExtractor
    {
      SafeDistributionArchiveExtractor actual;
      std::function<void(std::string_view)> stop;
      explicit Extractor(std::function<void(std::string_view)> callback) : stop(std::move(callback)) {}
      Result<fs::path> extract(ArchiveFormat format, const fs::path &path, const fs::path &stage) override
      { return actual.extract(format, path, stage); }
      Result<fs::path> extract_verified_bytes(ArchiveFormat format, std::string_view bytes, const fs::path &stage) override
      {
        stop("downloaded");
        const auto result = actual.extract_verified_bytes(format, bytes, stage);
        if (result.valid()) stop("extracted");
        return result;
      }
    };
    const auto archive = write_minimal_distribution_archive(root / "candidate.tar.gz");
    std::ifstream input(archive, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    FakeSource source; source.value = signed_fixture(bytes);
    FakeFetcher fetcher; fetcher.bytes = bytes;
    Extractor extractor{stop};
    Activator activator{home, stop}; Exposure exposure{root / "bin/vix", stop, std::move(approval)};
    ManagedInstallerRuntime installer{source, fetcher, extractor, activator, exposure};
    const auto result = installer.install(home, trusted_release_store(root), root / "bin/vix",
        *parse_host_platform("x86_64-linux-gnu").value);
    if (!result.valid()) { std::cerr << result.error->message << '\n'; return 1; }
    if (result.value->version != "2.4.0" || fs::exists(home / "install.pending.toml") ||
        !fs::is_regular_file(root / "bin/vix") || !fs::is_regular_file(home / "install.toml")) return 2;
    return 0;
  }

  int run_real_distribution_bootstrap(int argc, char **argv)
  {
    if (argc != 6)
      return 2;
    const fs::path installationRoot{argv[3]};
    const fs::path exposedExecutable{argv[4]};
    const auto trust = load_release_trust_store(argv[5]);
    if (!trust.valid())
      return 3;
    const std::string baseUrl{argv[2]};
    DistributionSourceConfig config;
    config.channels.emplace("stable", ChannelSource{baseUrl + "/manifest", baseUrl + "/signature"});
    HttpsReleaseManifestSource source{std::move(config)};
    HttpsDistributionArtifactFetcher fetcher;
    SafeTarGzExtractor extractor;
    PosixInstallationActivator activator{installationRoot};
    PosixExecutableExposure exposure{exposedExecutable};
    ManagedInstallerRuntime runtime{source, fetcher, extractor, activator, exposure};
    const auto host = detect_host_platform();
    if (!host.valid())
      return 4;
    const auto result =
        runtime.install(installationRoot, *trust.value, exposedExecutable, *host.value);
    if (!result.valid())
    {
      std::cerr << result.error->message << '\n';
      return 5;
    }
    std::cout << result.value->version << '\n';
    return 0;
  }
#endif
}

#ifndef _WIN32
int run_unmanaged_exposure_tests()
{
  const auto require = [](bool condition, const char *message) { if (!condition) throw std::runtime_error(message); };
  vix::cli::tests::DistributionTestDirectory fixture{"unmanaged-executable"};
  const auto root = fixture.root;
  const auto oldRoot = root / vix::cli::util::native_path_from_text("old distribution é");
  const auto bin = root / "user bin";
  const auto managed = root / "managed";
  fs::create_directories(oldRoot / "bin"); fs::create_directories(bin);
  fs::create_directories(managed / "current/bin");
  const auto write = [&](const fs::path &path, const std::string &bytes) {
    std::ofstream file(path, std::ios::binary); file << bytes; file.close();
    require(file.good(), "migration fixture could not be written");
    fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write | fs::perms::owner_exec);
  };
  write(oldRoot / "bin/vix", "original41");
  write(managed / "current/bin/vix", "managed candidate");
  const auto entry = bin / "vix", backup = bin / "vix.before-vix-managed";
  const auto relative = fs::relative(oldRoot / "bin/vix", bin);
  fs::create_symlink(relative, entry);
  fs::permissions(bin, fs::perms::group_write, fs::perm_options::add);
  require(!inspect_unmanaged_executable(entry).valid(), "group-writable executable directory was admitted for migration");
  fs::permissions(bin, fs::perms::owner_all);
  const auto observed = inspect_unmanaged_executable(entry);
  if (!observed.valid()) std::cerr << observed.error->message << '\n';
  require(observed.valid() && observed.value->symbolicTarget == relative,
      "unmanaged relative symbolic target was not retained");
  require(!ManagedExecutableExposure{entry}.expose(managed, managed / "current/bin/vix").valid() &&
      fs::read_symlink(entry) == relative && !fs::exists(backup), "unmanaged entry changed without explicit approval");
  ManagedExecutableExposure approved{entry, *observed.value};
  fs::remove(managed / "current/bin/vix");
  require(!approved.expose(managed, managed / "current/bin/vix").valid() && fs::read_symlink(entry) == relative && !fs::exists(backup),
      "missing new executable replaced a functional unmanaged entry");
  write(managed / "current/bin/vix", "managed candidate");
  write(oldRoot / "bin/vix", "modified42");
  require(!approved.expose(managed, managed / "current/bin/vix").valid() && fs::read_symlink(entry) == relative,
      "changed unmanaged content was overwritten after stale approval");
  write(oldRoot / "bin/vix", "original41");
  write(backup, "unrelated recovery file");
  require(!approved.expose(managed, managed / "current/bin/vix").valid() && fs::read_symlink(entry) == relative,
      "unrelated preexisting backup was overwritten");
  fs::remove(backup); // Fixture-owned unrelated file only.
  require(approved.expose(managed, managed / "current/bin/vix").valid() &&
      fs::read_symlink(entry) == fs::absolute(managed / "current/bin/vix") && fs::read_symlink(backup) == relative,
      "approved symbolic entry was not atomically exposed with an intact recovery copy");
  const auto recoveredLink = inspect_unmanaged_executable(backup);
  require(recoveredLink.valid() && recoveredLink.value->sha256 == observed.value->sha256 &&
      approved.expose(managed, managed / "current/bin/vix").valid(), "unchanged replacement was not idempotent");
  // Simulate the recoverable state after saving the old entry but before the
  // final atomic replacement. This is a state-replay test, not a signal test.
  fs::remove(entry); fs::create_symlink(relative, entry);
  require(approved.expose(managed, managed / "current/bin/vix").valid() && fs::read_symlink(backup) == relative,
      "complete preexisting recovery copy prevented a safe retry");
  fs::remove(entry); fs::remove(backup);
  write(entry, "regular executable41");
  const auto regular = inspect_unmanaged_executable(entry);
  require(regular.valid() && !regular.value->symbolicTarget, "regular unmanaged executable was not observed");
  require(ManagedExecutableExposure{entry, *regular.value}.expose(managed, managed / "current/bin/vix").valid(),
      "regular unmanaged executable replacement failed");
  const auto saved = inspect_unmanaged_executable(backup);
  require(saved.valid() && saved.value->sha256 == regular.value->sha256 && fs::is_symlink(entry),
      "regular executable recovery bytes were not preserved");
  fs::remove(entry); fs::remove(backup); fs::create_symlink(relative, entry);
  const auto concurrent = inspect_unmanaged_executable(entry);
  require(concurrent.valid(), "concurrent migration observation failed");
  const auto other = root / "other managed"; fs::create_directories(other / "current/bin");
  write(other / "current/bin/vix", "another managed candidate");
  std::barrier ready{2};
  const auto publish = [&](const fs::path &destination) {
    ready.arrive_and_wait();
    return ManagedExecutableExposure{entry, *concurrent.value}.expose(destination, destination / "current/bin/vix").valid();
  };
  auto first = std::async(std::launch::async, publish, managed);
  auto second = std::async(std::launch::async, publish, other);
  const bool firstWon = first.get(), secondWon = second.get();
  const auto recovered = inspect_unmanaged_executable(backup);
  require(firstWon != secondWon && recovered.valid() && recovered.value->sha256 == concurrent.value->sha256 &&
      fs::read_symlink(entry) == (firstWon ? managed : other) / "current/bin/vix",
      "concurrent different installations replaced a changed approval or damaged recovery content");
  fs::remove(entry); fs::create_symlink(relative, entry);
  const auto host = parse_host_platform("x86_64-linux-gnu");
  const auto receipt = serialize_install_receipt(InstallReceipt{1, "current", {3, 0, 2, {}}, *host.value,
      "stable", InstallKind::external, "fixture-manager", vix::cli::util::native_path_text(oldRoot)});
  require(receipt.valid(), "external receipt fixture could not be serialized");
  write(oldRoot / "install.toml", *receipt.value);
  require(!inspect_unmanaged_executable(entry).valid(), "externally managed executable was offered for unmanaged replacement");
  require(!inspect_unmanaged_executable(fs::path{"relative/vix"}).valid(), "ambiguous relative replacement was accepted");
  std::cout << "Approved user-owned executable exposure: refusal, changed content, backup collision, relative symlink, regular file, state replay, concurrency, idempotence and external ownership PASS\n";
  return 0;
}
#endif

int main(int argc, char **argv)
{
  if (argc == 2 && std::string_view{argv[1]} == "--ownership")
    return run_installation_ownership_tests();
  if (argc == 2 && std::string_view{argv[1]} == "--installation-paths")
  {
    const auto unicode = vix::cli::util::native_path_from_text("source \xc3\xa9/file with spaces");
    if (vix::cli::util::native_path_text(unicode) != "source \xc3\xa9/file with spaces")
      throw std::runtime_error("native path text did not round trip without locale conversion");
    const auto home = default_managed_vix_home(), executable = default_vix_executable_path();
    if (!home.valid() || !executable.valid())
    {
      std::cerr << (!home.valid() ? home.error->message : executable.error->message) << '\n';
      return 2;
    }
    std::cout << vix::cli::util::native_path_text(*home.value) << '\n'
              << vix::cli::util::native_path_text(*executable.value) << '\n';
    return 0;
  }
  if (argc == 2 && std::string_view{argv[1]} == "--verified-byte-input")
    return run_verified_archive_input_tests();
#if !defined(_WIN32)
  if (argc == 2 && std::string_view{argv[1]} == "--managed-uninstall")
    return run_managed_uninstallation_tests();
  if (argc == 2 && std::string_view{argv[1]} == "--unmanaged-exposure")
    return run_unmanaged_exposure_tests();
  if (argc == 4 && std::string_view{argv[1]} == "--installation-interruption-worker")
    return run_interrupted_install_worker(argv[2], argv[3]);
  if (argc == 2 && std::string_view{argv[1]} == "--installer-transactions")
    return run_installer_transaction_tests();
  if (argc > 1 && std::string_view{argv[1]} == "--real-distribution-bootstrap")
    return run_real_distribution_bootstrap(argc, argv);
#endif
  constexpr const char *archiveBytes = "archive-bytes";
  const auto host = parse_host_platform("x86_64-linux-gnu");
  assert(host.valid());

  {
    const auto root = make_root("verified-first");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    source.value.signature.signature[0] = source.value.signature.signature[0] == '0' ? '1' : '0';
    FakeFetcher fetcher;
    FakeExtractor extractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(!result.valid() && result.error->code == ErrorCode::invalid_signature);
    assert(source.calls == 1 && fetcher.calls == 0 && extractor.calls == 0);
  }

  {
    const auto root = make_root("upgrade");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    FakeFetcher fetcher;
    FakeExtractor extractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(result.valid() && result.value->kind == RuntimeOutcomeKind::upgraded);
    assert(source.calls == 1 && fetcher.calls == 1 && extractor.calls == 1);
    assert(activator.active == std::optional<std::string>{"2.4.0"});
    assert(fs::is_regular_file(root / "versions" / "2.4.0" / "bin" / "vix"));
    std::ifstream input(receipt, std::ios::binary);
    const std::string receiptBytes{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    const auto parsed = parse_install_receipt(receiptBytes);
    assert(parsed.valid() && (parsed.value->version == vix::cli::project::native::Version{2, 4, 0, {}}));
    assert(!fs::exists(root / "staging" / "2.4.0"));
  }

  {
    const auto root = make_root("reconcile-receipt-after-interruption");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes, "current", std::nullopt, {2, 4, 0, {}});
    FakeFetcher fetcher;
    FakeExtractor extractor;
    FakeActivator activator;
    activator.active = "2.4.0";
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(result.valid() && result.value->kind == RuntimeOutcomeKind::already_current);
    assert(source.calls == 1 && fetcher.calls == 0 && extractor.calls == 0);
    std::ifstream input(receipt, std::ios::binary);
    const std::string synchronizedReceipt{std::istreambuf_iterator<char>{input},
                                          std::istreambuf_iterator<char>{}};
    const auto parsed = parse_install_receipt(synchronizedReceipt);
    assert(parsed.valid() &&
           parsed.value->version == (vix::cli::project::native::Version{2, 4, 0, {}}));
  }

  {
    const auto root = make_root("real-archive-upgrade");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    const auto archivePath = write_minimal_distribution_archive(root / "fixture-release.tar.gz");
    std::ifstream archiveInput(archivePath, std::ios::binary);
    const std::string signedArchiveBytes{std::istreambuf_iterator<char>{archiveInput},
                                         std::istreambuf_iterator<char>{}};
    FakeSource source;
    source.value = signed_fixture(signedArchiveBytes);
    FakeFetcher fetcher;
    fetcher.bytes = signedArchiveBytes;
    SafeTarGzExtractor safeExtractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, safeExtractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(result.valid() && result.value->kind == RuntimeOutcomeKind::upgraded);
    assert(source.calls == 1 && fetcher.calls == 1);
    const auto installedExecutable = root / "versions" / "2.4.0" / "bin" / "vix";
    assert(fs::is_regular_file(installedExecutable));
#if !defined(_WIN32)
    assert((fs::status(installedExecutable).permissions() & fs::perms::owner_exec) !=
           fs::perms::none);
#endif
    std::ifstream installedSource(root / "versions" / "2.4.0" / "share" / "vix" / "distribution" /
                                  "source.toml");
    assert(installedSource.good());
    assert(!fs::exists(root / "staging" / "2.4.0"));
  }

  {
    const auto componentHost = parse_host_platform("x86_64-linux-gnu");
    const auto digest = digest_distribution_artifact(archiveBytes);
    assert(componentHost.valid() && digest.valid());
    unsupported_component_keeps_host_upgrade_fail_closed("host-component",
        ReleaseComponent{"host-tools", ComponentKind::host, *componentHost.value, {},
                         "https://releases.invalid/host-tools.tar.gz", ArchiveFormat::tar_gz,
                         *digest.value, {}, {}});
  }

  {
    const auto target = parse_target_platform("wasm32-wasip2");
    const auto digest = digest_distribution_artifact(archiveBytes);
    assert(target.valid() && digest.valid());
    optional_component_does_not_change_host_upgrade("target-sdk-component",
        ReleaseComponent{"wasm-sdk", ComponentKind::target_sdk, {}, *target.value,
                         "https://releases.invalid/wasm-sdk.tar.gz", ArchiveFormat::tar_gz,
                         *digest.value, {}, {}});
  }

  {
    const auto root = make_root("target-sdk-install");
    const auto trust = write_trust(root);
    const auto target = parse_target_platform("wasm32-wasip2");
    const auto otherTarget = parse_target_platform("android-arm64-v8a-api21");
    const auto digest = digest_distribution_artifact(archiveBytes);
    assert(target.valid() && otherTarget.valid() && digest.valid());
    fs::create_directories(root / "target-sdks" / otherTarget.value->triple / "2.4.0");
    std::ofstream(root / "target-sdks" / otherTarget.value->triple / "2.4.0" / "keep.txt") << "preserve";
    FakeSource source;
    source.value = signed_fixture(archiveBytes, "current",
        ReleaseComponent{"wasi-sdk-p2", ComponentKind::target_sdk, {}, *target.value,
                         "https://releases.invalid/wasi-sdk.tar.gz", ArchiveFormat::tar_gz,
                         *digest.value, static_cast<std::uint64_t>(std::char_traits<char>::length(archiveBytes)),
                         std::string{"target-sdks"}});
    FakeFetcher fetcher;
    FakeExtractor extractor;
    extractor.fail = true;
    TargetSdkInstallRuntime runtime{source, fetcher, extractor};
    const auto failed = runtime.install(root, trust, *target.value);
    assert(!failed.valid() && failed.error->code == ErrorCode::unsafe_archive);
    assert(!fs::exists(root / "target-sdks" / target.value->triple / "2.4.0"));

    extractor.fail = false;
    const auto installed = runtime.install(root, trust, *target.value);
    const auto expectedPath = root / "target-sdks" / target.value->triple / "2.4.0";
    assert(installed.valid() && installed.value->installationPath == expectedPath && !installed.value->alreadyInstalled);
    assert(fs::is_regular_file(expectedPath / "lib" / "cmake" / "Vix" / "VixConfig.cmake"));
    assert(fs::is_regular_file(expectedPath / "share" / "vix" / "target-sdk-install.toml"));
    const auto repeated = runtime.install(root, trust, *target.value);
    assert(repeated.valid() && repeated.value->alreadyInstalled && repeated.value->installationPath == expectedPath);
    assert(fs::exists(root / "versions" / "2.3.0"));
    assert(fs::is_regular_file(root / "target-sdks" / otherTarget.value->triple / "2.4.0" / "keep.txt"));
    source.value = signed_fixture(archiveBytes, "current",
        ReleaseComponent{"different-wasi-sdk", ComponentKind::target_sdk, {}, *target.value,
                         "https://releases.invalid/wasi-sdk.tar.gz", ArchiveFormat::tar_gz,
                         *digest.value, static_cast<std::uint64_t>(std::char_traits<char>::length(archiveBytes)),
                         std::string{"target-sdks"}});
    const auto collision = runtime.install(root, trust, *target.value);
    assert(!collision.valid() && collision.error->code == ErrorCode::already_installed);
    assert(source.calls == 4 && fetcher.calls == 2 && extractor.calls == 2);
  }

  {
    const auto root = make_root("bad-digest");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    FakeSource source;
    source.value = signed_fixture("different-bytes");
    FakeFetcher fetcher;
    FakeExtractor extractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(!result.valid() && result.error->code == ErrorCode::artifact_digest_mismatch);
    assert(extractor.calls == 0 && activator.activations == 0 && activator.active == std::optional<std::string>{"2.3.0"});
  }

  {
    const auto root = make_root("activation-failure");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    FakeFetcher fetcher;
    FakeExtractor extractor;
    FakeActivator activator;
    activator.failActivation = true;
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(!result.valid() && result.error->code == ErrorCode::activation_failed);
    assert(activator.active == std::optional<std::string>{"2.3.0"} && activator.rollbacks == 1);
    assert(!fs::exists(root / "versions" / "2.4.0"));
  }

  {
    const auto root = make_root("extraction-failure");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    FakeFetcher fetcher;
    FakeExtractor extractor;
    extractor.fail = true;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(!result.valid() && result.error->code == ErrorCode::unsafe_archive);
    assert(activator.activations == 0 && activator.active == std::optional<std::string>{"2.3.0"});
  }

  {
    const auto root = make_root("structure-failure");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    FakeFetcher fetcher;
    FakeExtractor extractor;
    extractor.omitRequiredStructure = true;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(!result.valid() && result.error->code == ErrorCode::invalid_distribution);
    assert(activator.activations == 0 && activator.active == std::optional<std::string>{"2.3.0"});
  }

#if !defined(_WIN32)
  {
    const auto root = make_root("non-executable-artifact");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    FakeFetcher fetcher;
    FakeExtractor fakeExtractor;
    fakeExtractor.executable = false;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, fakeExtractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(!result.valid() && result.error->code == ErrorCode::invalid_distribution);
    assert(activator.activations == 0 && activator.active == std::optional<std::string>{"2.3.0"});
  }
#endif

  {
    const auto root = make_root("wrong-generation");
    const auto receipt = write_receipt(root, InstallKind::managed, "vix2");
    const auto trust = write_trust(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    FakeFetcher fetcher;
    FakeExtractor extractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(!result.valid() && result.error->code == ErrorCode::wrong_generation);
    assert(source.calls == 0 && fetcher.calls == 0 && extractor.calls == 0);
  }

  {
    const auto root = make_root("external");
    const auto receipt = write_receipt(root, InstallKind::external);
    const auto trust = write_trust(root);
    FakeSource source;
    FakeFetcher fetcher;
    FakeExtractor extractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(result.valid() && result.value->kind == RuntimeOutcomeKind::externally_managed);
    assert(source.calls == 0 && fetcher.calls == 0 && extractor.calls == 0);
  }

  {
    const auto root = make_root("archive-owned");
    const auto receipt = write_receipt(root, InstallKind::archive);
    const auto trust = write_trust(root);
    FakeSource source;
    FakeFetcher fetcher;
    FakeExtractor extractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, extractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(result.valid() && result.value->kind == RuntimeOutcomeKind::unmanaged_install);
    assert(source.calls == 0 && fetcher.calls == 0 && extractor.calls == 0);
  }

  SafeTarGzExtractor extractor;
  const auto emptyZip = extractor.extract_verified_bytes(ArchiveFormat::zip, {}, {});
  assert(!emptyZip.valid() && emptyZip.error->code == ErrorCode::unsafe_archive);

  const auto archiveRoot = make_root("archive-safety");
  const auto archiveFile = write_tar_gz(archiveRoot / "safe.tar.gz", "bin/vix", '0', {}, "binary");
  const auto safe = extractor.extract(ArchiveFormat::tar_gz, archiveFile, archiveRoot / "safe-output");
  assert(safe.valid() && fs::is_regular_file(*safe.value / "bin" / "vix"));
  const auto traversal = write_tar_gz(archiveRoot / "traversal.tar.gz", "../outside");
  const auto rejectedTraversal = extractor.extract(ArchiveFormat::tar_gz, traversal, archiveRoot / "traversal-output");
  assert(!rejectedTraversal.valid() && rejectedTraversal.error->code == ErrorCode::unsafe_archive);
  const auto absolute = write_tar_gz(archiveRoot / "absolute.tar.gz", "/outside");
  const auto rejectedAbsolute = extractor.extract(ArchiveFormat::tar_gz, absolute, archiveRoot / "absolute-output");
  assert(!rejectedAbsolute.valid() && rejectedAbsolute.error->code == ErrorCode::unsafe_archive);
  const auto symlinkEscape = write_tar_gz(archiveRoot / "symlink.tar.gz", "bin/escape", '2', "../../outside");
  const auto rejectedSymlink = extractor.extract(ArchiveFormat::tar_gz, symlinkEscape, archiveRoot / "symlink-output");
  assert(!rejectedSymlink.valid() && rejectedSymlink.error->code == ErrorCode::unsafe_archive);

  {
    const auto root = make_root("oversized-receipt");
    const auto receipt = write_receipt(root);
    std::ofstream(receipt, std::ios::binary | std::ios::trunc)
        << std::string(maximum_install_receipt_bytes + 1, 'x');
    const auto trust = write_trust(root);
    FakeSource source;
    FakeFetcher fetcher;
    FakeExtractor fakeExtractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, fakeExtractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(!result.valid() && result.error->code == ErrorCode::invalid_receipt);
    assert(source.calls == 0 && fetcher.calls == 0 && fakeExtractor.calls == 0);
  }

#if !defined(_WIN32)
  {
    const auto root = make_root("unsafe-upgrade-lock");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    const auto outside = make_root("external-evidence") / "leave-intact";
    std::ofstream(outside, std::ios::binary) << "leave intact";
    fs::create_symlink(outside, root / "upgrade.lock");
    FakeSource source;
    FakeFetcher fetcher;
    FakeExtractor fakeExtractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, fakeExtractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(!result.valid() && result.error->code == ErrorCode::activation_failed);
    assert(source.calls == 0 && fetcher.calls == 0 && fakeExtractor.calls == 0);
    std::ifstream input(outside, std::ios::binary);
    assert((std::string{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}} ==
            "leave intact"));
  }

  {
    const auto root = make_root("unsafe-receipt-staging");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    const auto outside = make_root("external-evidence") / "leave-intact";
    std::ofstream(outside, std::ios::binary) << "leave intact";
    fs::create_symlink(outside, root / "install.toml.next");
    FakeSource source;
    FakeFetcher fetcher;
    FakeExtractor fakeExtractor;
    FakeActivator activator;
    UpgradeRuntime runtime{source, fetcher, fakeExtractor, activator};
    const auto result = runtime.run(receipt, trust, *host.value);
    assert(!result.valid() && result.error->code == ErrorCode::staging_failed);
    assert(source.calls == 0 && fetcher.calls == 0 && fakeExtractor.calls == 0);
    std::ifstream input(outside, std::ios::binary);
    assert((std::string{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}} ==
            "leave intact"));
  }
#endif

#if !defined(_WIN32)
  {
    const auto root = make_root("vix-dist-bootstrap-invalid-host");
    std::error_code ec;
    fs::create_directories(root, ec);
    const auto trust = trusted_release_store(root);
    FakeSource source;
    FakeFetcher fetcher;
    FakeExtractor packageExtractor;
    PosixInstallationActivator activator{root / "home"};
    FakeExposure exposure;
    ManagedInstallerRuntime runtime{source, fetcher, packageExtractor, activator, exposure};
    const HostPlatform invalidHost{};
    const auto result = runtime.install(root / "home", trust, root / "bin" / "vix", invalidHost);
    assert(!result.valid() && result.error->code == ErrorCode::invalid_value);
    assert(source.calls == 0 && fetcher.calls == 0 && packageExtractor.calls == 0 && exposure.calls == 0);
    assert(!fs::exists(root / "home"));
  }

  {
    const auto root = make_root("vix-dist-bootstrap-success");
    std::error_code ec;
    fs::create_directories(root, ec);
    const auto trust = trusted_release_store(root);
    FakeSource source;
    const auto target = parse_target_platform("wasm32-wasip2");
    const auto componentDigest = digest_distribution_artifact(archiveBytes);
    assert(target.valid() && componentDigest.valid());
    source.value = signed_fixture(archiveBytes, "current",
        ReleaseComponent{"wasi-sdk-p2", ComponentKind::target_sdk, {}, *target.value,
                         "https://releases.invalid/wasi-sdk.tar.gz", ArchiveFormat::tar_gz,
                         *componentDigest.value, {}, std::string{"target-sdks"}});
    FakeFetcher fetcher;
    FakeExtractor packageExtractor;
    PosixInstallationActivator activator{root / "home"};
    const auto exposed = root / "user-bin" / "vix";
    PosixExecutableExposure exposure{exposed};
    ManagedInstallerRuntime runtime{source, fetcher, packageExtractor, activator, exposure};
    const auto bootstrap_host = parse_host_platform("x86_64-linux-gnu");
    assert(bootstrap_host.valid());
    const auto home = root / "home";
    const auto result = runtime.install(home, trust, exposed, *bootstrap_host.value);
    assert(result.valid() && result.value->version == "2.4.0");
    assert(source.calls == 1 && fetcher.calls == 1 && packageExtractor.calls == 1);
    assert(fs::is_symlink(exposed));
    assert(fs::read_symlink(exposed) == fs::absolute(home / "current" / "bin" / "vix"));
    const auto active = activator.current_version();
    assert(active.valid() && active.value->value() == "2.4.0");
    std::ifstream receiptInput(home / "install.toml", std::ios::binary);
    const std::string receiptText{std::istreambuf_iterator<char>{receiptInput}, std::istreambuf_iterator<char>{}};
    const auto receipt = parse_install_receipt(receiptText);
    assert(receipt.valid() && receipt.value->installKind == InstallKind::managed &&
           receipt.value->generation == "current" && receipt.value->channel == "stable");
  }

  {
    const auto root = make_root("vix-dist-bootstrap-reject");
    std::error_code ec;
    fs::create_directories(root, ec);
    const auto trust = trusted_release_store(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes, "vix2");
    FakeFetcher fetcher;
    FakeExtractor packageExtractor;
    PosixInstallationActivator activator{root / "home"};
    FakeExposure exposure;
    ManagedInstallerRuntime runtime{source, fetcher, packageExtractor, activator, exposure};
    const auto bootstrap_host = parse_host_platform("x86_64-linux-gnu");
    const auto result = runtime.install(root / "home", trust, root / "bin" / "vix", *bootstrap_host.value);
    assert(!result.valid() && result.error->code == ErrorCode::wrong_generation);
    assert(fetcher.calls == 0 && packageExtractor.calls == 0 && exposure.calls == 0);
    const auto active = activator.current_version();
    assert(active.valid() && !active.value->has_value());
  }

  {
    const auto root = make_root("vix-dist-bootstrap-invalid-signature");
    std::error_code ec;
    fs::create_directories(root, ec);
    const auto trust = trusted_release_store(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    source.value.signature.signature[0] = source.value.signature.signature[0] == 'A' ? 'B' : 'A';
    FakeFetcher fetcher;
    FakeExtractor packageExtractor;
    PosixInstallationActivator activator{root / "home"};
    FakeExposure exposure;
    ManagedInstallerRuntime runtime{source, fetcher, packageExtractor, activator, exposure};
    const auto bootstrap_host = parse_host_platform("x86_64-linux-gnu");
    const auto result = runtime.install(root / "home", trust, root / "bin" / "vix", *bootstrap_host.value);
    assert(!result.valid() && result.error->code == ErrorCode::invalid_signature);
    assert(fetcher.calls == 0 && packageExtractor.calls == 0 && exposure.calls == 0);
  }

  {
    const auto root = make_root("vix-dist-bootstrap-existing");
    std::error_code ec;
    fs::create_directories(root / "home" / "versions" / "2.3.0", ec);
    const auto trust = trusted_release_store(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    FakeFetcher fetcher;
    FakeExtractor packageExtractor;
    PosixInstallationActivator activator{root / "home"};
    assert(activator.activate("2.3.0").valid());
    FakeExposure exposure;
    ManagedInstallerRuntime runtime{source, fetcher, packageExtractor, activator, exposure};
    const auto bootstrap_host = parse_host_platform("x86_64-linux-gnu");
    const auto result = runtime.install(root / "home", trust, root / "bin" / "vix", *bootstrap_host.value);
    assert(!result.valid() && result.error->code == ErrorCode::already_installed);
    assert(source.calls == 0 && fetcher.calls == 0 && packageExtractor.calls == 0);
    const auto current = activator.current_version();
    assert(current.valid() && current.value->value() == "2.3.0");
  }

  {
    const auto root = make_root("vix-dist-bootstrap-host-digest");
    std::error_code ec;
    fs::create_directories(root, ec);
    const auto trust = trusted_release_store(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    FakeFetcher fetcher;
    FakeExtractor packageExtractor;
    PosixInstallationActivator activator{root / "home"};
    FakeExposure exposure;
    ManagedInstallerRuntime runtime{source, fetcher, packageExtractor, activator, exposure};
    const auto arm = parse_host_platform("aarch64-linux-gnu");
    assert(arm.valid());
    const auto unsupported_arch_install = runtime.install(root / "home", trust, root / "bin" / "vix", *arm.value);
    assert(!unsupported_arch_install.valid() && unsupported_arch_install.error->code == ErrorCode::unsupported_host_artifact);
    assert(fetcher.calls == 0 && packageExtractor.calls == 0);

    source.value = signed_fixture(archiveBytes);
    fetcher.bytes = "different-archive-bytes";
    const auto bootstrap_host = parse_host_platform("x86_64-linux-gnu");
    const auto mismatch = runtime.install(root / "home", trust, root / "bin" / "vix", *bootstrap_host.value);
    assert(!mismatch.valid() && mismatch.error->code == ErrorCode::artifact_digest_mismatch);
    assert(packageExtractor.calls == 0 && exposure.calls == 0);
  }

  {
    const auto root = make_root("vix-dist-bootstrap-unsafe");
    std::error_code ec;
    fs::create_directories(root, ec);
    const auto trust = trusted_release_store(root);
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    FakeFetcher fetcher;
    FakeExtractor packageExtractor;
    packageExtractor.fail = true;
    PosixInstallationActivator activator{root / "home"};
    FakeExposure exposure;
    ManagedInstallerRuntime runtime{source, fetcher, packageExtractor, activator, exposure};
    const auto bootstrap_host = parse_host_platform("x86_64-linux-gnu");
    const auto result = runtime.install(root / "home", trust, root / "bin" / "vix", *bootstrap_host.value);
    assert(!result.valid() && result.error->code == ErrorCode::unsafe_archive);
    assert(exposure.calls == 0 && !fs::exists(root / "home" / "current"));
    assert(!fs::exists(root / "home" / "install.toml"));
  }

  {
    const auto root = make_root("vix-dist-bootstrap-upgrade");
    std::error_code ec;
    fs::create_directories(root, ec);
    const auto trustPath = write_trust(root);
    const auto trust = load_release_trust_store(trustPath);
    assert(trust.valid());
    const auto home = root / "managed";
    const auto pluginRecord = root / "user-data" / "vix" / "plugins" / "records" / "atlas.toml";
    fs::create_directories(pluginRecord.parent_path());
    std::ofstream(pluginRecord, std::ios::binary) << "format = 1\nname = \"atlas\"\n";
    const auto pluginRecordBefore = [&]
    {
      std::ifstream input(pluginRecord, std::ios::binary);
      return std::string{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    }();
    const auto bootstrap_host = parse_host_platform("x86_64-linux-gnu");
    FakeSource source;
    source.value = signed_fixture(archiveBytes, "current", {}, {2, 3, 0, {}});
    FakeFetcher fetcher;
    FakeExtractor packageExtractor;
    PosixInstallationActivator activator{home};
    FakeExposure exposure;
    ManagedInstallerRuntime installer{source, fetcher, packageExtractor, activator, exposure};
    const auto installed = installer.install(home, *trust.value, root / "bin" / "vix", *bootstrap_host.value);
    assert(installed.valid() && installed.value->version == "2.3.0");
    assert(fs::is_directory(home / "versions" / "2.3.0"));

    source.value = signed_fixture(archiveBytes);
    UpgradeRuntime upgrader{source, fetcher, packageExtractor, activator};
    const auto upgraded = upgrader.run(home / "install.toml", trustPath, *bootstrap_host.value);
    assert(upgraded.valid() && upgraded.value->kind == RuntimeOutcomeKind::upgraded &&
           upgraded.value->version == std::optional<std::string>{"2.4.0"});
    const auto activeB = activator.current_version();
    assert(activeB.valid() && activeB.value->value() == "2.4.0");
    {
      std::ifstream input(pluginRecord, std::ios::binary);
      assert((std::string{std::istreambuf_iterator<char>{input},
                          std::istreambuf_iterator<char>{}} == pluginRecordBefore));
    }
    assert(fs::is_directory(home / "versions" / "2.3.0") && fs::is_directory(home / "versions" / "2.4.0"));
    assert(!fs::exists(home / "staging" / "2.4.0"));
    assert(activator.rollback(std::optional<std::string>{"2.3.0"}).valid());
    const auto rolledBack = activator.current_version();
    assert(rolledBack.valid() && rolledBack.value->value() == "2.3.0");
  }
#endif

  {
    const auto root = make_root("concurrent-upgrade");
    const auto receipt = write_receipt(root);
    const auto trust = write_trust(root);
    FakeActivator activator;
    fs::create_directories(root / "staging");
    std::ofstream(root / "staging" / "abandoned-partial") << "partial";
    FakeSource source;
    source.value = signed_fixture(archiveBytes);
    FakeFetcher fetcher;
    FakeExtractor concurrentExtractor;
    UpgradeRuntime runtime{source, fetcher, concurrentExtractor, activator};
    const auto concurrentHost = parse_host_platform("x86_64-linux-gnu");
    assert(concurrentHost.valid());
    std::barrier start{3};
    std::array<std::optional<Result<RuntimeOutcome>>, 2> results;
    std::thread first{[&]
                      {
                        start.arrive_and_wait();
                        results[0] = runtime.run(receipt, trust, *concurrentHost.value);
                      }};
    std::thread second{[&]
                       {
                         start.arrive_and_wait();
                         results[1] = runtime.run(receipt, trust, *concurrentHost.value);
                       }};
    start.arrive_and_wait();
    first.join();
    second.join();
    assert(results[0] && results[0]->valid() && results[1] && results[1]->valid());
    const auto upgradedCount =
        static_cast<int>(results[0]->value->kind == RuntimeOutcomeKind::upgraded) +
        static_cast<int>(results[1]->value->kind == RuntimeOutcomeKind::upgraded);
    const auto currentCount =
        static_cast<int>(results[0]->value->kind == RuntimeOutcomeKind::already_current) +
        static_cast<int>(results[1]->value->kind == RuntimeOutcomeKind::already_current);
    assert(upgradedCount == 1 && currentCount == 1 && fetcher.calls == 1);
    const auto active = activator.current_version();
    assert(active.valid() && active.value->value() == "2.4.0");
    assert(fs::is_empty(root / "staging"));
  }
#if !defined(_WIN32)
  {
    const auto root = make_root("vix managed activation with spaces");
    std::error_code ec;
    fs::create_directories(root / "versions" / "2.3.0", ec);
    fs::create_directories(root / "versions" / "2.4.0", ec);
    assert(!ec);
    PosixInstallationActivator activator{root};
    assert(activator.activate("2.3.0").valid());
    assert(activator.activate("2.4.0").valid());
    const auto currentNew = activator.current_version();
    assert(currentNew.valid() && currentNew.value->value() == "2.4.0");
    assert(activator.rollback(std::optional<std::string>{"2.3.0"}).valid());
    const auto currentOld = activator.current_version();
    assert(currentOld.valid() && currentOld.value->value() == "2.3.0");
  }
#else
  {
    const auto root = make_root("windows-managed-activation");
    fs::create_directories(root / "versions/2.3.0");
    fs::create_directories(root / "versions/2.4.0");
    fs::create_directories(root / "versions/2.3.0/bin");
    fs::create_directories(root / "versions/2.4.0/bin");
    std::ofstream(root / "versions/2.3.0/bin/vix.exe", std::ios::binary) << "old";
    std::ofstream(root / "versions/2.4.0/bin/vix.exe", std::ios::binary) << "new";
    ManagedInstallationActivator activator{root};
    const auto initial = activator.current_version();
    assert(initial.valid() && !initial.value->has_value());
    assert(activator.activate("2.3.0").valid());
    assert(activator.activate("2.4.0").valid());
    const auto changed = activator.current_version();
    assert(changed.valid() && changed.value->value() == "2.4.0");
    ManagedExecutableExposure exposure{root / "bin/vix.exe"};
    assert(exposure.expose(root, root / "current/bin/vix.exe").valid());
    assert(exposure.expose(root, root / "current/bin/vix.exe").valid());
    assert(fs::is_regular_file(root / "bin/vix.exe"));
    assert(activator.rollback(std::optional<std::string>{"2.3.0"}).valid());
    assert(activator.rollback({}).valid());
    const auto removed = activator.current_version();
    assert(removed.valid() && !removed.value->has_value());
  }
#endif
}
