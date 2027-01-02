#include <vix/cli/project/native/PackageCommandRuntime.hpp>
#include <vix/cli/project/native/Validation.hpp>
#include <vix/cli/project/native/NativeDependencyMutation.hpp>
#include <vix/cli/project/native/Lockfile.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/diagnostics/IssueAdapters.hpp>
#include <vix/cli/project/native/NativeDevelopmentRuntime.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include "../src/project/native/ManifestComments.hpp"

#include <algorithm>
#include <cstdio>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

using namespace vix::cli::project::native;

// Keep fixture checks active in Release builds, where assert is compiled out.
#define CHECK(expression) do { \
  if (!(expression)) { \
    std::fprintf(stderr, "check failed at %s:%d: %s\n", __FILE__, __LINE__, #expression); \
    std::abort(); \
  } \
} while (false)

namespace
{
  void comment_projection_tests()
  {
    const auto canonical = [](std::string_view text)
    {
      std::ostringstream output;
      output << toml::parse(text) << '\n';
      return output.str();
    };
    const auto check = [&](const std::string &original, const std::string &candidate,
                           const std::vector<std::string> &comments)
    {
      const auto result = manifest_comments::preserve(original, candidate);
      CHECK(toml::parse(result) == toml::parse(candidate));
      for (const auto &comment : comments)
      {
        const auto found = result.find(comment);
        CHECK(found != result.npos);
        CHECK(result.find(comment, found + comment.size()) == result.npos);
      }
      CHECK(manifest_comments::preserve(result, candidate) == result);
      return result;
    };
    const std::string original = R"toml(# keep-documentation
format = 1 # keep-format
[project]
name = "Ω # literal" # keep-name
[[targets]] # keep-target
name = 'app'
sources = [
  'C:\folder # literal\Ω.cpp', # keep-source
  'second.cpp',
]
metadata = { 'key#literal' = 'value#literal' } # keep-inline-table
notes = """first # literal
second # literal""" # keep-multiline

# keep-trailing-example
# [[targets]]
# name = "another"
)toml";
    const auto result = check(original, canonical(original), {"# keep-documentation", "# keep-format", "# keep-name",
        "# keep-target", "# keep-source", "# keep-inline-table", "# keep-multiline", "# keep-trailing-example", "# [[targets]]"});
    CHECK(result.find("# keep-documentation") < result.find("format ="));
    CHECK(result.find("# keep-trailing-example") > result.find("[[targets]]\n"));
    const std::string windows = "\xEF\xBB\xBF# keep-windows-header\r\nformat=1\r\n[project]\r\nname='Ω project' # keep-windows-name\r\n";
    check(windows, canonical(windows), {"# keep-windows-header", "# keep-windows-name"});
    const std::string dotted = "format=1\nproject.name='Ω project' # keep-dotted-name\n";
    check(dotted, canonical(dotted), {"# keep-dotted-name"});
    const std::string repeated = "[[items]]\nname='same' # keep-duplicate-first\n"
                                 "[[items]]\nname='same' # keep-duplicate-second\n";
    check(repeated, canonical(repeated), {"# keep-duplicate-first", "# keep-duplicate-second"});
    const std::string packages = R"toml(format=1
[[packages]] # keep-first-package
alias='first' # keep-first-alias
[[packages]] # keep-second-package
alias='second' # keep-second-alias
)toml";
    auto reduced = toml::parse(packages);
    auto *array = reduced["packages"].as_array();
    CHECK(array && array->size() == 2);
    array->erase(array->begin());
    std::ostringstream formatted;
    formatted << reduced << '\n';
    check(packages, formatted.str(), {"# keep-first-package", "# keep-first-alias", "# keep-second-package", "# keep-second-alias"});
    CHECK(manifest_comments::preserve("name='hash # data'", "name='other'\n") == "name='other'\n");
    bool rejected = false;
    try { (void)manifest_comments::preserve("format=[\n# incomplete\n", "format=1\n"); }
    catch (const std::exception &) { rejected = true; }
    CHECK(rejected);
    rejected = false;
    try { (void)manifest_comments::preserve(std::string(manifest_comments::maximum_bytes + 1, '#'), "format=1\n"); }
    catch (const std::exception &) { rejected = true; }
    CHECK(rejected);
  }

  std::optional<std::string> read_environment(const char *name)
  {
#ifdef _WIN32
    char *value = nullptr;
    std::size_t length = 0;
    CHECK(_dupenv_s(&value, &length, name) == 0);
    const auto result = value ? std::optional<std::string>{value} : std::nullopt;
    std::free(value);
    return result;
#else
    const char *value = std::getenv(name);
    return value ? std::optional<std::string>{value} : std::nullopt;
#endif
  }

  void set_environment(const char *name, const std::string &value)
  {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    setenv(name, value.c_str(), 1);
#endif
  }

  void clear_environment(const char *name)
  {
#ifdef _WIN32
    _putenv_s(name, "");
#else
    unsetenv(name);
#endif
  }

  std::string write_config(const std::filesystem::path &path, const std::string &text)
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << text;
    output.close();
    CHECK(output.good());
    return path.string();
  }

  constexpr const char *content_digest = "sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  constexpr const char *git_commit = "0123456789abcdef0123456789abcdef01234567";

  bool same_revision(const GitRevisionRequirement &left, const GitRevisionRequirement &right)
  {
    if (left.index() != right.index()) return false;
    return std::visit([&](const auto &value)
    {
      const auto *other = std::get_if<std::decay_t<decltype(value)>>(&right);
      return other && value.value == other->value;
    }, left);
  }

  PackageContract registry_contract(const RegistryPackageIdentity &identity, Version version)
  {
    PackageContract contract;
    contract.identity = RegistryPackageContractIdentity{identity, std::move(version)};
    contract.integration = NativeVixIntegration{};
    contract.exports.push_back({"api", NativeExportMapping{"api"}});
    return contract;
  }

  struct CommandMetadataSource final : PackageMetadataSource
  {
    std::vector<RegistryCandidate> releases;
    std::optional<GitResolution> git;
    std::optional<std::string> registryFailure;
    int registryCalls{0};
    int gitCalls{0};
    RegistryQueryResult registry_releases(const RegistryPackageIdentity &identity) override
    {
      ++registryCalls;
      if (registryFailure) return {false, {}, *registryFailure};
      RegistryQueryResult result;
      for (const auto &release : releases)
        if (release.identity == identity) result.releases.push_back(release);
      return result;
    }
    GitQueryResult resolve_git(const GitPackageIdentity &identity,
      const GitRevisionRequirement &revision) override
    {
      ++gitCalls;
      if (!git || git->normalizedRepository != identity.normalizedRepository ||
          !same_revision(git->requestedRevision, revision))
        return {GitQueryStatus::not_found, std::nullopt, "scripted Git revision missing"};
      return {GitQueryStatus::found, git, {}};
    }
  };

  struct CommandGitDefaults final : GitDefaultBranchSource
  {
    std::string branch{"main"};
    int calls{0};
    bool fail{false};
    GitDefaultBranchResult discover_default_branch(const GitPackageIdentity &) override
    { ++calls; return fail ? GitDefaultBranchResult{std::nullopt, "no symbolic HEAD"} :
        GitDefaultBranchResult{branch, {}}; }
  };

  std::string read_file(const std::filesystem::path &path)
  {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
  }

  void command_parser_tests()
  {
    CHECK(valid_git_repository_identity("ssh://git@example.invalid/repo.git"));
    const auto local = vix::cli::util::native_path_text(std::filesystem::temp_directory_path() /
        std::filesystem::path{u8"repository with spaces Ω.git"});
    CHECK(valid_git_repository_identity(local));
    CHECK(!valid_git_repository_identity(local + "\n"));
    CHECK(!valid_git_repository_identity("relative repository with spaces"));
    CHECK(!valid_git_repository_identity("https://example.invalid/repository with spaces.git"));
    CHECK(!valid_git_repository_identity("--upload-pack=bad@host:repo"));
    CHECK(parse_native_add_arguments({"ssh://git@example.invalid/repo.git", "--branch", "main"})
              .valid());
    auto parsed = parse_native_add_arguments({"fmt/fmt", "--version", "compatible=10.2.0"});
    CHECK(parsed.valid());
    CHECK(parsed.value->requirement);
    const auto &registry = std::get<RegistryRequirement>(parsed.value->requirement->source);
    CHECK(registry.identity.registry == "vix" && registry.identity.publisher == "fmt" &&
      registry.identity.name == "fmt");

    parsed = parse_native_add_arguments({"acme/math", "--registry", "corp", "--version", "exact=2.1.0"});
    CHECK(parsed.valid());
    CHECK(std::get<RegistryRequirement>(parsed.value->requirement->source).identity.registry == "corp");
    parsed = parse_native_add_arguments({"acme/math", "--registry", "corp"});
    CHECK(parsed.valid() && parsed.value->implicitStableRegistry &&
      parsed.value->implicitStableRegistry->registry == "corp");
    parsed = parse_native_add_arguments({"fmt/fmt"});
    CHECK(parsed.valid() && parsed.value->implicitStableRegistry &&
      parsed.value->implicitStableRegistry->registry == "vix");
    CHECK(!parse_native_add_arguments({"bad//name", "--version", "exact=1.0.0"}).valid());
    CHECK(!parse_native_add_arguments({"fmt/fmt", "--version", "nonsense=1.0.0"}).valid());

    parsed = parse_native_add_arguments({"https://example.org/acme/math.git", "--commit",
      "0123456789abcdef0123456789abcdef01234567"});
    CHECK(parsed.valid());
    CHECK(parsed.value->requirement && std::holds_alternative<GitRequirement>(parsed.value->requirement->source));
    parsed = parse_native_add_arguments({"git@example.org:acme/math.git", "--branch", "release/1.x"});
    CHECK(parsed.valid());
    parsed = parse_native_add_arguments({"git@example.org:acme/math.git"});
    CHECK(parsed.valid() && parsed.value->implicitDefaultBranch);
    parsed = parse_native_add_arguments({"https://example.org/acme/math.git", "--tag", "v1.2"});
    CHECK(parsed.valid());
    parsed = parse_native_add_arguments({"https://example.org/acme/math.git"});
    CHECK(parsed.valid() && parsed.value->implicitDefaultBranch);
    CHECK(!parse_native_add_arguments({"https://example.org/acme/math.git", "--branch", "main",
      "--tag", "v1"}).valid());
    CHECK(!parse_native_add_arguments({"owner/repo", "--branch", "main"}).valid());
    for (const auto *url :
         {"https://token:secret@example.org/a.git", "https://example.org/a.git?token=secret",
          "ssh://user:secret@example.org/a.git", "https://example.org/a.git#secret"})
    {
      const auto invalid = parse_native_add_arguments({url, "--branch", "main"});
      CHECK(!invalid.valid());
      for (const auto &issue : invalid.issues)
        CHECK(issue.message.find("secret") == std::string::npos);
      CHECK(!valid_git_repository_identity(url));
    }

    auto removal = parse_native_remove_arguments({"fmt/fmt"});
    CHECK(removal.valid() && std::get<RegistryPackageIdentity>(removal.value->identity).registry == "vix");
    removal = parse_native_remove_arguments({"fmt/fmt", "--registry", "corp"});
    CHECK(removal.valid() && std::get<RegistryPackageIdentity>(removal.value->identity).registry == "corp");
    removal = parse_native_remove_arguments({"https://example.org/acme/math.git"});
    CHECK(removal.valid() && std::holds_alternative<GitPackageIdentity>(removal.value->identity));
    CHECK(!parse_native_remove_arguments({"fmt/fmt", "--version", "exact=1.0.0"}).valid());
    CHECK(parse_native_update_arguments({}).valid());
    CHECK(!parse_native_update_arguments({"fmt/fmt"}).valid());
  }

  void runtime_configuration_tests()
  {
    namespace fs = std::filesystem;
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::temp_directory_path() / ("vix-runtime-config-" + std::to_string(nonce));
    CHECK(fs::create_directories(root));
    const auto valid = R"toml(format = 1

[[registry]]
id = "vix"
authority-id = "root"
locations = ["https://mirror.example", "file:///tmp/mirror"]

[[registry]]
id = "corp"
authority-id = "root"
locations = ["https://corp.example/"]

[[trusted-key]]
authority-id = "root"
key-id = "key-a"
algorithm = "ed25519"
public-key = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"

[[trusted-key]]
authority-id = "root"
key-id = "key-b"
algorithm = "ed25519"
public-key = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
)toml";
    const auto path = fs::path{write_config(root / "registries.toml", valid)};
    auto result = load_registry_runtime_configuration(path);
    CHECK(result.valid());
    CHECK(result.configuration->registries.size() == 2);
    CHECK(result.configuration->registries[0].id == "vix");
    CHECK(result.configuration->registries[0].locations.size() == 2);
    CHECK(result.configuration->registries[0].locations[0].descriptor == "https://mirror.example");
    CHECK(result.configuration->authorities.size() == 2);
    CHECK(result.configuration->authorities[0].registryId == "vix" &&
      result.configuration->authorities[0].authorityId == "root");
    CHECK(result.configuration->trustedKeys.size() == 1);
    CHECK(result.configuration->trustedKeys[0].keys.size() == 2);
    std::string runtimeDiagnostic;
    auto configuredRuntime = OnlinePackageMetadataRuntime::create(*result.configuration,
      root / "metadata-configured", root / "git-configured", runtimeDiagnostic);
    CHECK(configuredRuntime && configuredRuntime->has_registry("vix") &&
      configuredRuntime->has_registry("corp"));

    auto malformed = load_registry_runtime_configuration(write_config(root / "duplicate.toml",
      "format=1\n[[registry]]\nid='vix'\nauthority-id='a'\nlocations=['https://a']\n"
      "[[registry]]\nid='vix'\nauthority-id='b'\nlocations=['https://b']\n"));
    CHECK(!malformed.valid());
    malformed = load_registry_runtime_configuration(write_config(root / "unsupported-format.toml", "format=2\n"));
    CHECK(!malformed.valid());
    malformed = load_registry_runtime_configuration(write_config(root / "duplicate-key.toml",
      "format=1\n[[trusted-key]]\nauthority-id='a'\nkey-id='k'\nalgorithm='ed25519'\npublic-key='" +
      std::string(64, 'a') + "'\n[[trusted-key]]\nauthority-id='a'\nkey-id='k'\nalgorithm='ed25519'\npublic-key='" +
      std::string(64, 'b') + "'\n"));
    CHECK(!malformed.valid());
    malformed = load_registry_runtime_configuration(write_config(root / "bad-key.toml",
      "format=1\n[[trusted-key]]\nauthority-id='a'\nkey-id='k'\nalgorithm='ed25519'\npublic-key='bad'\n"));
    CHECK(!malformed.valid());
    malformed = load_registry_runtime_configuration(write_config(root / "bad-algorithm.toml",
      "format=1\n[[trusted-key]]\nauthority-id='a'\nkey-id='k'\nalgorithm='rsa'\npublic-key='" +
      std::string(64, 'a') + "'\n"));
    CHECK(!malformed.valid());
    malformed = load_registry_runtime_configuration(write_config(root / "http.toml",
      "format=1\n[[registry]]\nid='vix'\nauthority-id='a'\nlocations=['http://example.org']\n"));
    CHECK(!malformed.valid());
    malformed = load_registry_runtime_configuration(write_config(root / "unknown-scheme.toml",
      "format=1\n[[registry]]\nid='vix'\nauthority-id='a'\nlocations=['ftp://example.org']\n"));
    CHECK(!malformed.valid());
    malformed = load_registry_runtime_configuration(write_config(root / "remote-file.toml",
      "format=1\n[[registry]]\nid='vix'\nauthority-id='a'\nlocations=['file://host/path']\n"));
    CHECK(!malformed.valid());

    const auto missing = load_registry_runtime_configuration(root / "missing.toml");
    CHECK(missing.valid() && missing.configuration->registries.empty());
    const auto oldConfig = read_environment("XDG_CONFIG_HOME");
    const auto oldState = read_environment("XDG_STATE_HOME");
    const auto oldHome = read_environment("HOME");
    const auto oldOverride = read_environment("VIX_REGISTRY_CONFIG");
    set_environment("HOME", root.string());
    set_environment("XDG_CONFIG_HOME", (root / "xdg-config").string());
    set_environment("XDG_STATE_HOME", (root / "xdg-state").string());
    clear_environment("VIX_REGISTRY_CONFIG");
    CHECK(registry_runtime_configuration_path() == root / "xdg-config/vix/registries.toml");
    CHECK(metadata_state_path() == root / "xdg-state/vix/metadata");
    auto official = load_active_registry_runtime_configuration();
    CHECK(official.valid() && official.configuration->registries.size() == 1);
    CHECK(official.configuration->registries[0].id == "vix");
    CHECK(official.configuration->registries[0].locations[0].descriptor ==
      "https://api.registry.vixcpp.com");
    CHECK(official.configuration->authorities.size() == 1);
    CHECK(official.configuration->authorities[0].authorityId == "vix-authority");
    CHECK(official.configuration->trustedKeys.size() == 1);
    CHECK(official.configuration->trustedKeys[0].authorityId == "vix-authority");
    CHECK(official.configuration->trustedKeys[0].keys.empty());
    CHECK(official.configuration->trustedKeys[0].recoveryPublicKeyHex ==
      "8e001c6edaa85d962ac5698a30b87e1fc9c20e03aa089a08cf9960f04bbd55dd");
    set_environment("VIX_REGISTRY_CONFIG", path.string());
    CHECK(registry_runtime_configuration_path() == path);
    auto overridden = load_active_registry_runtime_configuration();
    CHECK(overridden.valid() && overridden.configuration->registries.size() == 2);
    CHECK(overridden.configuration->registries[0].locations[0].descriptor ==
      "https://mirror.example");
    CHECK(overridden.configuration->authorities[0].authorityId == "root");
    CHECK(overridden.configuration->trustedKeys.size() == 1);
    CHECK(overridden.configuration->trustedKeys[0].authorityId == "root");
    CHECK(overridden.configuration->trustedKeys[0].recoveryPublicKeyHex.empty());
    const auto privateOnly = write_config(root / "private-only.toml",
      "format=1\n[[registry]]\nid='corp'\nauthority-id='corp-root'\n"
      "locations=['https://corp.example']\n[[trusted-key]]\nauthority-id='corp-root'\n"
      "key-id='corp-1'\nalgorithm='ed25519'\npublic-key='" + std::string(64, 'a') + "'\n");
    set_environment("VIX_REGISTRY_CONFIG", privateOnly);
    auto withPrivate = load_active_registry_runtime_configuration();
    CHECK(withPrivate.valid() && withPrivate.configuration->registries.size() == 2);
    CHECK(withPrivate.configuration->registries[0].id == "corp");
    CHECK(withPrivate.configuration->trustedKeys.size() == 2);
    CHECK(withPrivate.configuration->trustedKeys[0].authorityId == "corp-root");
    CHECK(withPrivate.configuration->trustedKeys[1].authorityId == "vix-authority");
    const auto invalidOverride = write_config(root / "invalid-override.toml", "format=2\n");
    set_environment("VIX_REGISTRY_CONFIG", invalidOverride);
    CHECK(!load_active_registry_runtime_configuration().valid());
    clear_environment("VIX_REGISTRY_CONFIG");
    set_environment("XDG_CONFIG_HOME", "");
    CHECK(registry_runtime_configuration_path() == root / ".config/vix/registries.toml");
    set_environment("XDG_STATE_HOME", "");
    CHECK(metadata_state_path() == root / ".local/state/vix/metadata");
    if (oldConfig) set_environment("XDG_CONFIG_HOME", *oldConfig); else clear_environment("XDG_CONFIG_HOME");
    if (oldState) set_environment("XDG_STATE_HOME", *oldState); else clear_environment("XDG_STATE_HOME");
    if (oldHome) set_environment("HOME", *oldHome); else clear_environment("HOME");
    if (oldOverride) set_environment("VIX_REGISTRY_CONFIG", *oldOverride); else clear_environment("VIX_REGISTRY_CONFIG");

    RegistryRuntimeConfiguration empty;
    std::string diagnostic;
    auto runtime = OnlinePackageMetadataRuntime::create(empty, root / "metadata", root / "git", diagnostic);
    CHECK(runtime && !runtime->has_registry("vix"));
    fs::remove_all(root);
  }

  void command_flow_tests()
  {
    namespace fs = std::filesystem;
    const auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::canonical(fs::temp_directory_path()) /
      ("vix-command-flow-" + std::to_string(nonce));
    CHECK(fs::create_directories(root));
    NativeProject project;
    project.name = "command-flow";
    const auto manifest = serialize_native_manifest(project);
    CHECK(manifest.valid());
    {
      std::ofstream output(root / "vix.toml", std::ios::binary);
      output << "# retained command-flow header\n" << *manifest.text
             << "\n# retained command-flow tail\n";
      std::ofstream legacy(root / "vix.json", std::ios::binary);
      legacy << "ignored";
      std::ofstream legacyApp(root / "vix.app", std::ios::binary);
      legacyApp << "ignored app";
      CHECK(output.good() && legacy.good() && legacyApp.good());
    }

    CommandMetadataSource source;
    const RegistryPackageIdentity identity{"vix", "fmt", "fmt"};
    Version registryVersion{1, 2, 0, std::nullopt};
    source.releases.push_back({identity, registryVersion, content_digest,
      registry_contract(identity, registryVersion)});
    CHECK(run_native_add_command_with_source({"fmt/fmt", "--version", "compatible=1.0.0"}, root, source) == 0);
    auto resolvedLock = read_file(root / "vix.lock");
    CHECK(!resolvedLock.empty() && source.registryCalls == 1);
    const auto manifestAfterRegistryAdd = read_file(root / "vix.toml");
    CHECK(manifestAfterRegistryAdd.find("# retained command-flow header") != manifestAfterRegistryAdd.npos);
    CHECK(manifestAfterRegistryAdd.find("# retained command-flow tail") != manifestAfterRegistryAdd.npos);
    std::ostringstream missingOutput;
    auto *previousError = std::cerr.rdbuf(missingOutput.rdbuf());
    const auto failedAdd = run_native_add_command_with_source(
      {"missing/pkg", "--version", "exact=1.0.0"}, root, source);
    std::cerr.rdbuf(previousError);
    CHECK(failedAdd != 0);
    CHECK(missingOutput.str().find("package not found") != std::string::npos);
    CHECK(missingOutput.str().find("package: missing/pkg") != std::string::npos);
    std::ostringstream missingImplicitOutput;
    previousError = std::cerr.rdbuf(missingImplicitOutput.rdbuf());
    const auto missingImplicit = run_native_add_command_with_source({"missing/pkg"}, root, source);
    std::cerr.rdbuf(previousError);
    CHECK(missingImplicit != 0);
    CHECK(missingImplicitOutput.str().find("error[P0000]: package not found") != std::string::npos);
    CHECK(missingImplicitOutput.str().find("package: missing/pkg") != std::string::npos);
    CHECK(missingImplicitOutput.str().find("registry: vix") != std::string::npos);
    CHECK(missingImplicitOutput.str().find("--version") == std::string::npos);
    source.registryFailure = "Registry connection refused at https://localhost:8443";
    std::ostringstream unavailableOutput;
    previousError = std::cerr.rdbuf(unavailableOutput.rdbuf());
    const auto unavailable = run_native_add_command_with_source({"missing/pkg"}, root, source);
    std::cerr.rdbuf(previousError);
    CHECK(unavailable != 0);
    CHECK(unavailableOutput.str().find("error[P0000]: Registry connection refused") != std::string::npos);
    CHECK(unavailableOutput.str().find("package: missing/pkg") != std::string::npos);
    CHECK(unavailableOutput.str().find("registry: vix") != std::string::npos);
    CHECK(unavailableOutput.str().find("endpoint: https://localhost:8443") != std::string::npos);
    CHECK(unavailableOutput.str().find("package not found") == std::string::npos);
    source.registryFailure.reset();
    const auto versionRoot = root / "missing-version";
    CHECK(fs::create_directories(versionRoot));
    write_config(versionRoot / "vix.toml", *manifest.text);
    std::ostringstream versionOutput;
    previousError = std::cerr.rdbuf(versionOutput.rdbuf());
    const auto missingVersion = run_native_add_command_with_source(
      {"fmt/fmt", "--version", "exact=99.0.0"}, versionRoot, source);
    std::cerr.rdbuf(previousError);
    CHECK(missingVersion != 0);
    CHECK(versionOutput.str().find("requested package version not found") != std::string::npos);
    CHECK(versionOutput.str().find("requested: 99.0.0") != std::string::npos);
    CHECK(versionOutput.str().find("available: 1.2.0") != std::string::npos);
    CHECK(read_file(root / "vix.toml") == manifestAfterRegistryAdd);
    CHECK(read_file(root / "vix.lock") == resolvedLock);

    const RegistryPackageIdentity inferredIdentity{"vix", "acme", "math"};
    const Version stableOlder{1, 0, 0, std::nullopt};
    const Version stableNewest{1, 4, 0, std::nullopt};
    const Version prereleaseNewer{2, 0, 0, std::string{"beta.1"}};
    source.releases.push_back({inferredIdentity, stableOlder, content_digest,
      registry_contract(inferredIdentity, stableOlder)});
    source.releases.push_back({inferredIdentity, prereleaseNewer, content_digest,
      registry_contract(inferredIdentity, prereleaseNewer)});
    source.releases.push_back({inferredIdentity, stableNewest, content_digest,
      registry_contract(inferredIdentity, stableNewest)});
    CHECK(run_native_add_command_with_source({"acme/math"}, root, source) == 0);
    auto inferredManifest = parse_native_manifest_file(root / "vix.toml");
    CHECK(inferredManifest.valid());
    const auto &inferredRequirement = std::get<RegistryRequirement>(inferredManifest.value->packages.back().source);
    CHECK(inferredRequirement.identity == inferredIdentity);
    const auto &inferredVersion = std::get<CompatibleVersion>(inferredRequirement.version).version;
    CHECK(inferredVersion == stableNewest);

    const auto beforeNoStableManifest = read_file(root / "vix.toml");
    const auto beforeNoStableLock = read_file(root / "vix.lock");
    const RegistryPackageIdentity noStableIdentity{"vix", "acme", "preview-only"};
    const Version onlyPrerelease{9, 0, 0, std::string{"rc.1"}};
    source.releases.push_back({noStableIdentity, onlyPrerelease, content_digest,
      registry_contract(noStableIdentity, onlyPrerelease)});
    std::ostringstream prereleaseOutput;
    previousError = std::cerr.rdbuf(prereleaseOutput.rdbuf());
    CHECK(run_native_add_command_with_source({"acme/preview-only"}, root, source) != 0);
    std::cerr.rdbuf(previousError);
    CHECK(prereleaseOutput.str().find("package has only prerelease versions") != std::string::npos);
    CHECK(prereleaseOutput.str().find("package: acme/preview-only") != std::string::npos);
    const RegistryPackageIdentity yankedIdentity{"vix", "acme", "withdrawn"};
    source.releases.push_back({yankedIdentity, stableNewest, content_digest,
      registry_contract(yankedIdentity, stableNewest), "yanked", "withdrawn for testing"});
    std::ostringstream yankedOutput;
    previousError = std::cerr.rdbuf(yankedOutput.rdbuf());
    CHECK(run_native_add_command_with_source({"acme/withdrawn"}, root, source) != 0);
    std::cerr.rdbuf(previousError);
    CHECK(yankedOutput.str().find("no eligible stable release") != std::string::npos);
    NativeDevelopmentResult revokedBuild;
    revokedBuild.code = NativeDevelopmentErrorCode::package_preparation_failure;
    revokedBuild.diagnostic = "package version has been revoked\npackage: acme/withdrawn@1.4.0\n"
      "reason: Authenticated withdrawal";
    const auto buildFinding = vix::cli::diagnostics::from_native_failure(
      revokedBuild, "Native build failed");
    CHECK(buildFinding.notes.size() == 3);
    CHECK(buildFinding.notes[0] == "package version has been revoked");
    CHECK(buildFinding.notes[1] == "package: acme/withdrawn@1.4.0");
    CHECK(buildFinding.notes[2] == "reason: Authenticated withdrawal");
    CHECK(read_file(root / "vix.toml") == beforeNoStableManifest);
    CHECK(read_file(root / "vix.lock") == beforeNoStableLock);

    const auto beforeGitDiscoveryFailureManifest = read_file(root / "vix.toml");
    const auto beforeGitDiscoveryFailureLock = read_file(root / "vix.lock");
    CommandGitDefaults missingGitDefaults;
    missingGitDefaults.fail = true;
    CHECK(run_native_add_command_with_source({"https://example.invalid/org/unavailable.git"},
      root, source, &missingGitDefaults) != 0);
    CHECK(missingGitDefaults.calls == 1);
    CHECK(read_file(root / "vix.toml") == beforeGitDiscoveryFailureManifest);
    CHECK(read_file(root / "vix.lock") == beforeGitDiscoveryFailureLock);

    const std::string repository{"https://example.invalid/org/math.git"};
    const GitRevisionRequirement branch{BranchRevision{"main"}};
    PackageContract gitContract;
    gitContract.identity = GitPackageContractIdentity{};
    gitContract.integration = NativeVixIntegration{};
    gitContract.exports.push_back({"api", NativeExportMapping{"api"}});
    source.git = GitResolution{repository, branch, git_commit, content_digest, gitContract};
    CommandGitDefaults gitDefaults;
    gitDefaults.branch = "trunk";
    const GitRevisionRequirement trunk{BranchRevision{"trunk"}};
    source.git->requestedRevision = trunk;
    CHECK(run_native_add_command_with_source({repository}, root, source, &gitDefaults) == 0);
    CHECK(gitDefaults.calls == 1);
    const auto manifestAfterBothAdds = read_file(root / "vix.toml");
    CHECK(manifestAfterBothAdds != manifestAfterRegistryAdd);
    auto afterImplicitGit = parse_native_manifest_file(root / "vix.toml");
    CHECK(afterImplicitGit.valid());
    const auto gitRoot = std::find_if(afterImplicitGit.value->packages.begin(), afterImplicitGit.value->packages.end(),
      [](const auto &requirement) { return std::holds_alternative<GitRequirement>(requirement.source); });
    CHECK(gitRoot != afterImplicitGit.value->packages.end());
    CHECK(std::get<BranchRevision>(std::get<GitRequirement>(gitRoot->source).revision).value == "trunk");
    const int discoveriesBeforeOverrides = gitDefaults.calls;
    const std::vector<std::pair<std::vector<std::string>, GitRevisionRequirement>> overrides{
      {{repository, "--branch", "main"}, BranchRevision{"main"}},
      {{repository, "--tag", "v1.0"}, TagRevision{"v1.0"}},
      {{repository, "--commit", git_commit}, CommitRevision{git_commit}}
    };
    std::size_t overrideIndex = 0;
    for (const auto &[arguments, revision] : overrides)
    {
      const auto overrideRoot = root / ("explicit-git-" + std::to_string(overrideIndex++));
      CHECK(fs::create_directories(overrideRoot));
      std::ofstream output(overrideRoot / "vix.toml", std::ios::binary);
      output << *manifest.text;
      output.close();
      CHECK(output.good());
      source.git->requestedRevision = revision;
      CHECK(run_native_add_command_with_source(arguments, overrideRoot, source, &gitDefaults) == 0);
    }
    CHECK(gitDefaults.calls == discoveriesBeforeOverrides);
    source.git->requestedRevision = trunk;
    const auto beforeUpdateLock = read_file(root / "vix.lock");

    registryVersion = {1, 5, 0, std::nullopt};
    source.releases.push_back({identity, registryVersion, content_digest,
      registry_contract(identity, registryVersion)});
    const std::string updatedCommit{"1123456789abcdef0123456789abcdef01234567"};
    source.git->commit = updatedCommit;
    CHECK(run_native_update_command_with_source({}, root, source) == 0);
    CHECK(read_file(root / "vix.toml") == manifestAfterBothAdds);
    CHECK(read_file(root / "vix.lock") != beforeUpdateLock);
    const auto lockedBeforeRemove = parse_lockfile_file(root / "vix.lock");
    CHECK(lockedBeforeRemove.valid());

    const int sourceCallsBeforeRegistryRemove = source.registryCalls + source.gitCalls;
    CHECK(run_native_remove_command_with_source({"fmt/fmt"}, root, source) == 0);
    CHECK(source.registryCalls + source.gitCalls == sourceCallsBeforeRegistryRemove);
    const auto lockedAfterRemove = parse_lockfile_file(root / "vix.lock");
    CHECK(lockedAfterRemove.valid());
    for (const auto &node : lockedAfterRemove.value->nodes)
    {
      const auto found = std::find_if(lockedBeforeRemove.value->nodes.begin(),
        lockedBeforeRemove.value->nodes.end(), [&](const LockNode &old)
        { return std::visit([](const auto &value) { return value.id; }, old) ==
                 std::visit([](const auto &value) { return value.id; }, node); });
      CHECK(found != lockedBeforeRemove.value->nodes.end());
      CHECK(std::visit([](const auto &value) { return value.contentDigest; }, *found) ==
            std::visit([](const auto &value) { return value.contentDigest; }, node));
    }
    auto remaining = parse_native_manifest_file(root / "vix.toml");
    CHECK(remaining.valid() && remaining.value->packages.size() == 2);
    const auto hasRegistryRoot = [&](const RegistryPackageIdentity &expected)
    {
      return std::any_of(remaining.value->packages.begin(), remaining.value->packages.end(),
        [&](const PackageRequirement &requirement)
        {
          const auto *registry = std::get_if<RegistryRequirement>(&requirement.source);
          return registry && registry->identity == expected;
        });
    };
    const auto hasGitRoot = [&](const std::string &expectedRepository)
    {
      return std::any_of(remaining.value->packages.begin(), remaining.value->packages.end(),
        [&](const PackageRequirement &requirement)
        {
          const auto *git = std::get_if<GitRequirement>(&requirement.source);
          return git && git->normalizedRepository == expectedRepository;
        });
    };
    CHECK(!hasRegistryRoot(identity));
    CHECK(hasRegistryRoot(inferredIdentity));
    CHECK(hasGitRoot(repository));
    const int sourceCallsBeforeGitRemove = source.registryCalls + source.gitCalls;
    CHECK(run_native_remove_command_with_source({repository}, root, source) == 0);
    CHECK(source.registryCalls + source.gitCalls == sourceCallsBeforeGitRemove);
    remaining = parse_native_manifest_file(root / "vix.toml");
    CHECK(remaining.valid() && remaining.value->packages.size() == 1);
    CHECK(!hasRegistryRoot(identity));
    CHECK(hasRegistryRoot(inferredIdentity));
    CHECK(!hasGitRoot(repository));
    CHECK(fs::exists(root / "vix.lock"));

    const int sourceCallsBeforeLastRemove = source.registryCalls + source.gitCalls;
    CHECK(run_native_remove_command_with_source({"acme/math"}, root, source) == 0);
    CHECK(source.registryCalls + source.gitCalls == sourceCallsBeforeLastRemove);
    remaining = parse_native_manifest_file(root / "vix.toml");
    CHECK(remaining.valid() && remaining.value->packages.empty());
    CHECK(!fs::exists(root / "vix.lock"));
    const auto finalManifest = read_file(root / "vix.toml");
    for (const auto comment : {"# retained command-flow header", "# retained command-flow tail"})
    {
      const auto first = finalManifest.find(comment);
      CHECK(first != finalManifest.npos);
      CHECK(finalManifest.find(comment, first + std::string_view{comment}.size()) == finalManifest.npos);
    }
    fs::remove_all(root);
  }
}

int main()
{
  comment_projection_tests();
  namespace d = vix::cli::diagnostics;
  const ParseIssue malformed{ParseErrorCode::toml_syntax_error, "project.name",
    "missing closing bracket", ValidationLocation{"vix.toml", 3, 7}};
  NativeDevelopmentResult nativeFailure;
  nativeFailure.code = NativeDevelopmentErrorCode::build_failure;
  nativeFailure.projectError = vix::cli::project::ProjectError::configuration_required;
  nativeFailure.diagnostic = "raw backend evidence";
  nativeFailure.output = nativeFailure.diagnostic;
  nativeFailure.captureComplete = false;
  const auto nativeDiagnostic = d::from_native_failure(nativeFailure, "Native build failed");
  CHECK(nativeDiagnostic.domainCode == "NativeDevelopmentErrorCode:" +
      std::to_string(static_cast<int>(NativeDevelopmentErrorCode::build_failure)));
  CHECK(nativeDiagnostic.notes.size() == 2);
  CHECK(nativeDiagnostic.notes[0] == "project issue: configuration_required");
  CHECK(nativeDiagnostic.notes[1] == "Process evidence capture is incomplete");
  CHECK(nativeDiagnostic.title == "Native build failed");
  nativeFailure.output.clear();
  nativeFailure.diagnostic = "configure could not launch the selected compiler";
  const auto setupDiagnostic = d::from_native_failure(nativeFailure, "Native build failed");
  CHECK(setupDiagnostic.identity == "build.unrecognized");
  CHECK(setupDiagnostic.notes[1] == nativeFailure.diagnostic);
  nativeFailure.diagnostic.assign(5000, 'x');
  const auto boundedContext = d::from_native_failure(nativeFailure, "Native build failed");
  CHECK(boundedContext.notes[1].size() == 4096);
  CHECK(boundedContext.notes[2].find("presentation limit") != std::string::npos);
  NativeDependencyMutationIssue mutationIssue{};
  mutationIssue.message = "mutation fixture";
  mutationIssue.subject = "fixture/package";
  const auto mutationDiagnostic = d::from_mutation_issue(mutationIssue);
  CHECK(mutationDiagnostic.title == mutationIssue.message);
  CHECK(mutationDiagnostic.notes[0] == "subject: fixture/package");
  const auto manifestDiagnostic = d::from_parse_issue(malformed);
  if (manifestDiagnostic.identity != "manifest.toml_syntax_error" ||
      manifestDiagnostic.domainCode != "toml_syntax_error" ||
      !manifestDiagnostic.primary || manifestDiagnostic.primary->line != 3 ||
      manifestDiagnostic.primary->column != 7 ||
      manifestDiagnostic.notes != std::vector<std::string>{"field: project.name"})
    throw std::runtime_error("manifest issue adapter lost structured metadata");
  std::ostringstream manifestOutput;
  d::present_diagnostic(manifestDiagnostic, d::Category::manifest, manifestOutput,
                        {d::ColorMode::never, false});
  if (manifestOutput.str() !=
      "error[M1001]: missing closing bracket\n  --> vix.toml:3:7\n"
      "  = note: field: project.name\n")
    throw std::runtime_error("manifest issue rendering changed");
  const auto packageDiagnostic = d::from_package_issue(
    {NativePackageInstallIssueCode::lock_missing, "vix.lock", "lock required"});
  if (packageDiagnostic.identity != "package.lock_missing" ||
      packageDiagnostic.domainCode != "NativePackageInstallIssueCode:2" ||
      packageDiagnostic.notes != std::vector<std::string>{"subject: vix.lock"})
    throw std::runtime_error("package issue adapter lost identity or subject");
  for (const auto code : {NativePackageInstallIssueCode::offline_content_missing,
                          NativePackageInstallIssueCode::corrupt_cached_content})
  {
    const auto finding = d::from_package_issue({code, "package/subject", "reported issue"});
    CHECK(finding.identity == (code == NativePackageInstallIssueCode::offline_content_missing ?
      "package.offline_content_missing" : "package.unrecognized"));
    CHECK(finding.notes == std::vector<std::string>{"subject: package/subject"});
    CHECK(!finding.domainCode.empty());
  }
  for (const auto code : {ParseErrorCode::unsupported_format, ParseErrorCode::wrong_type,
                          ParseErrorCode::io_error})
  {
    const auto finding = d::from_parse_issue({code, "project.name", "reported issue", std::nullopt});
    CHECK(finding.identity == "manifest.unrecognized");
    CHECK(!finding.primary && finding.domainCode == to_string(code));
  }
  const auto registryDiagnostic = d::from_registry_issue(
    {RegistryDirectoryErrorCode::duplicate_registry_id, "duplicate", "registry repeated"});
  if (registryDiagnostic.identity != "registry.invalid_directory" ||
      registryDiagnostic.domainCode != "RegistryDirectoryErrorCode:1" ||
      registryDiagnostic.notes != std::vector<std::string>{"subject: duplicate"})
    throw std::runtime_error("Registry issue adapter lost identity or subject");
  command_parser_tests();
  runtime_configuration_tests();
  command_flow_tests();
}
