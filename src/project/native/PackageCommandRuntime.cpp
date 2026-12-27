#include <vix/cli/project/native/PackageCommandRuntime.hpp>
#include <vix/cli/diagnostics/IssueAdapters.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>
#include <vix/cli/Style.hpp>
#include <vix/cli/util/Ui.hpp>
#include <vix/cli/util/OperationProgress.hpp>
#include <vix/cli/util/ProjectMutation.hpp>
#include <vix/env/Legacy.hpp>

#include <vix/cli/project/native/GitPackageMetadataSource.hpp>
#include <vix/cli/project/native/MetadataStorage.hpp>
#include <vix/cli/project/native/NativeDependencyMutation.hpp>
#include <vix/cli/project/native/OnlinePackageMetadataSource.hpp>
#include <vix/cli/project/native/RegistryContentTransport.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/project/native/Validation.hpp>

#include <vix/engine/detail/tomlplusplus/toml.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>

#include <vix/requests/Url.hpp>

namespace vix::cli::project::native
{
  namespace fs = std::filesystem;
  namespace
  {
    PackageCommandParseResult<ParsedAddCommand> add_failure(PackageCommandParseCode code, std::string message)
    { return {std::nullopt, {{code, std::move(message)}}}; }
    PackageCommandParseResult<ParsedRemoveCommand> remove_failure(PackageCommandParseCode code, std::string message)
    { return {std::nullopt, {{code, std::move(message)}}}; }
    PackageCommandParseResult<bool> update_failure(PackageCommandParseCode code, std::string message)
    { return {std::nullopt, {{code, std::move(message)}}}; }

    bool valid_git_argument(std::string_view value)
    {
      if (!valid_git_repository_identity(value) ||
          value.find_first_of(" \t\r\n?#") != std::string_view::npos ||
          value.find('\0') != std::string_view::npos)
        return false;
      const auto scheme = value.find("://");
      const bool url = scheme != std::string_view::npos && scheme > 0 &&
        value.find('/', scheme + 3) != std::string_view::npos;
      const bool scp = value.find('@') != std::string_view::npos && value.find(':') != std::string_view::npos;
      if (!url && !scp)
        return false;
      if (scheme != std::string_view::npos && (value.substr(0, scheme) == "http" ||
          value.substr(0, scheme) == "https") && value.substr(scheme + 3).find('@') != std::string_view::npos)
        return false;
      return true;
    }

    std::optional<std::string> git_alias(std::string_view repository)
    {
      auto end = repository.find_first_of("?#");
      if (end == std::string_view::npos) end = repository.size();
      auto path = repository.substr(0, end);
      while (!path.empty() && path.back() == '/') path.remove_suffix(1);
      const auto slash = path.find_last_of("/:");
      auto name = path.substr(slash == std::string_view::npos ? 0 : slash + 1);
      if (name.ends_with(".git")) name.remove_suffix(4);
      std::string result{"git-"};
      bool hyphen = false;
      for (const char raw : name)
      {
        const auto value = static_cast<unsigned char>(raw);
        if ((value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z') ||
            (value >= '0' && value <= '9'))
        {
          result.push_back(static_cast<char>(std::tolower(value)));
          hyphen = false;
        }
        else if (!hyphen && !result.empty())
        {
          result.push_back('-');
          hyphen = true;
        }
      }
      while (!result.empty() && result.back() == '-') result.pop_back();
      if (result == "git" || !valid_package_alias(result)) return std::nullopt;
      return result;
    }

    std::optional<std::string> env_value(const char *name)
    {
      const char *value = vix::env::legacy::getenv(name);
      if (!value || value[0] == '\0') return std::nullopt;
      return std::string{value};
    }

    bool metadata_location(std::string_view descriptor)
    {
      if (descriptor.starts_with("file:///"))
      {
        const auto path = descriptor.substr(7);
        return !path.empty() && path.front() == '/' && !path.starts_with("//") &&
          descriptor.find_first_of("?#") == std::string_view::npos &&
          descriptor.find('\0') == std::string_view::npos;
      }
      if (!descriptor.starts_with("https://") || descriptor.find_first_of("?#") != std::string_view::npos ||
          descriptor.find('@') != std::string_view::npos)
        return false;
      try
      {
        const auto url = vix::requests::Url::parse(std::string{descriptor});
        return url.is_https() && url.query().empty() && url.fragment().empty();
      }
      catch (...) { return false; }
    }

    std::string node_string(const toml::node &node, std::string_view field)
    {
      const auto value = node.value<std::string>();
      if (!value || value->empty()) throw std::runtime_error(std::string{field} + " must be a non-empty string");
      return *value;
    }

    const toml::node &required_node(const toml::table &table, std::string_view key)
    {
      const auto *node = table.get(key);
      if (!node) throw std::runtime_error("missing field: " + std::string{key});
      return *node;
    }

    void strict_keys(const toml::table &table, std::initializer_list<std::string_view> allowed,
      std::string_view owner)
    {
      for (const auto &[key, value] : table)
      {
        (void)value;
        const auto name = std::string_view{key.str()};
        if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
          throw std::runtime_error("unknown " + std::string{owner} + " field: " + std::string{name});
      }
    }

    template <typename T>
    const T &required_table(const toml::table &table, std::string_view key)
    {
      const auto *node = table.get(key);
      const auto *value = node ? node->as<T>() : nullptr;
      if (!value) throw std::runtime_error("missing or invalid field: " + std::string{key});
      return *value;
    }

    int report_parse_issue(const PackageCommandParseIssue &issue)
    {
      diagnostics::present_diagnostic(diagnostics::from_package_parse_issue(issue), diagnostics::Category::arguments, std::cerr);
      return 2;
    }

    int report_mutation_result(const NativeDependencyMutationResult &result)
    {
      if (result.valid())
      {
        if (!util::quiet_progress)
        {
          switch (result.action)
          {
          case NativeDependencyMutationAction::added:
          {
            style::message(std::cout, style::MessageKind::success,
              "Added " + (result.packageName.empty() ? result.alias : result.packageName) + "@" + result.resolved);
            std::string exports = "Exports ";
            for (std::size_t i = 0; i < result.exports.size(); ++i)
              exports += (i ? ", " : "") + result.exports[i];
            style::message(std::cout, style::MessageKind::note, exports);
            if (!result.associatedTarget.empty())
              style::message(std::cout, style::MessageKind::progress,
                "Using " + result.exports.front() + " in " + result.associatedTarget);
            break;
          }
          case NativeDependencyMutationAction::already_added:
            style::message(std::cout, style::MessageKind::success,
              "Already added " + (result.packageName.empty() ? result.alias : result.packageName) + "@" + result.resolved);
            break;
          case NativeDependencyMutationAction::removed:
            style::message(std::cout, style::MessageKind::success,
              "Removed " + (result.packageName.empty() ? result.alias : result.packageName));
            break;
          case NativeDependencyMutationAction::updated:
            for (const auto &change : result.changes)
            {
              if (change.before.empty())
                style::message(std::cout, style::MessageKind::success, "Added " + change.package + "@" + change.after);
              else if (change.after.empty())
                style::message(std::cout, style::MessageKind::success, "Removed " + change.package + "@" + change.before);
              else
                style::message(std::cout, style::MessageKind::success,
                  "Updated " + change.package + " " + change.before + " -> " + change.after);
            }
            style::message(std::cout, style::MessageKind::success,
              std::string(result.changes.empty() ? "Up to date" : "Finished") + " " +
              std::to_string(result.changes.size()) + " changed, " +
              std::to_string(result.unchanged) + " unchanged");
            break;
          case NativeDependencyMutationAction::none:
            style::message(std::cout, style::MessageKind::success, "Up to date dependencies");
            break;
          }
          for (const auto &warning : result.warnings)
          {
            const auto separator = warning.find(": ");
            style::message(std::cout, style::MessageKind::warning,
              "warning: " + (separator == std::string::npos ? warning : warning.substr(0, separator)));
            if (separator != std::string::npos && separator + 2 < warning.size())
              std::cout << "  = note: " << warning.substr(separator + 2) << '\n';
          }
        }
        return 0;
      }
      if (!result.issues.empty())
      {
        for (std::size_t i = 0; i < std::min<std::size_t>(result.issues.size(), 64); ++i)
          diagnostics::present_diagnostic(diagnostics::from_mutation_issue(result.issues[i]),
              result.issues[i].manifestIssue ? diagnostics::Category::manifest :
                diagnostics::Category::package, std::cerr);
        if (result.issues.size() > 64)
          style::error("Dependency diagnostics incomplete; finding limit reached.", diagnostics::Category::package);
      }
      else style::error("dependency mutation failed", diagnostics::Category::package);
      return 1;
    }

    RegistryRuntimeConfigurationResult load_default_registry_config()
    {
      return load_active_registry_runtime_configuration();
    }

    std::unique_ptr<OnlinePackageMetadataRuntime> make_runtime(
      const RegistryRuntimeConfiguration &configuration, std::string &diagnostic)
    {
      auto metadataRoot = metadata_state_path();
      if (metadataRoot.empty() && !configuration.registries.empty())
      {
        diagnostic = "cannot determine durable Vix metadata state path; set HOME or XDG_STATE_HOME";
        return nullptr;
      }
      try
      {
        const auto gitRoot = fs::temp_directory_path() / "vix-git-metadata-work";
        return OnlinePackageMetadataRuntime::create(configuration, metadataRoot, gitRoot, diagnostic);
      }
      catch (const std::exception &error)
      {
        diagnostic = std::string{"cannot determine temporary Git metadata work path: "} + error.what();
        return nullptr;
      }
    }

    // Registry configuration is consulted only when the graph actually requests it.
    class DeferredMetadata final : public PackageMetadataSource, public GitDefaultBranchSource
    {
      NativeGitCommandRunner runner_;
      GitPackageMetadataSource git_{fs::temp_directory_path() / "vix-git-metadata", runner_};
      std::unique_ptr<OnlinePackageMetadataRuntime> registry_;

    public:
      RegistryQueryResult registry_releases(const RegistryPackageIdentity &identity) override
      {
        if (!registry_)
        {
          const auto config = load_default_registry_config();
          if (!config.valid())
            return {false, {}, "invalid Registry runtime configuration: " + config.diagnostic};
          if (identity.registry == "vix")
          {
            const auto authority = std::find_if(config.configuration->authorities.begin(),
                config.configuration->authorities.end(), [](const auto &entry)
                { return entry.registryId == "vix"; });
            const auto trusted = authority == config.configuration->authorities.end() ?
                config.configuration->trustedKeys.end() :
                std::find_if(config.configuration->trustedKeys.begin(),
                    config.configuration->trustedKeys.end(), [&](const auto &entry)
                    { return entry.authorityId == authority->authorityId &&
                        (!entry.keys.empty() || !entry.recoveryPublicKeyHex.empty()); });
            if (trusted == config.configuration->trustedKeys.end())
              return {false, {}, "official Registry trust is not configured; install its verified "
                      "Ed25519 public key in registries.toml before acquiring packages"};
          }
          std::string error;
          registry_ = make_runtime(*config.configuration, error);
          if (!registry_)
            return {false, {}, "cannot initialize Registry metadata: " + error};
        }
        return registry_->source().registry_releases(identity);
      }
      GitQueryResult resolve_git(const GitPackageIdentity &identity,
                                 const GitRevisionRequirement &revision) override
      {
        return git_.resolve_git(identity, revision);
      }
      GitDefaultBranchResult discover_default_branch(const GitPackageIdentity &identity) override
      {
        return git_.discover_default_branch(identity);
      }
    };

    bool requirement_matches_identity(const PackageRequirement &requirement, const PackageIdentity &identity)
    {
      if (const auto *registry = std::get_if<RegistryRequirement>(&requirement.source))
      {
        const auto *requested = std::get_if<RegistryPackageIdentity>(&identity);
        return requested && registry->identity == *requested;
      }
      const auto &git = std::get<GitRequirement>(requirement.source);
      const auto *requested = std::get_if<GitPackageIdentity>(&identity);
      return requested && git.normalizedRepository == requested->normalizedRepository &&
        git.repositoryRoot == requested->repositoryRoot;
    }

    std::optional<PackageRequirement> infer_add_requirement(const ParsedAddCommand &parsed,
      PackageMetadataSource &source, GitDefaultBranchSource *gitDefaults,
      NativeDependencyMutationIssue &failure)
    {
      if (parsed.requirement) return parsed.requirement;
      if (parsed.implicitStableRegistry)
      {
        const auto &identity = *parsed.implicitStableRegistry;
        failure.subject = "registry:" + identity.registry + '/' + identity.publisher + '/' + identity.name;
        const auto query = source.registry_releases(*parsed.implicitStableRegistry);
        if (!query.succeeded)
        {
          failure.code = NativeDependencyMutationCode::metadata_failure;
          failure.message = query.diagnostic.empty() ?
            "verified Registry release metadata is unavailable" : query.diagnostic;
          return std::nullopt;
        }
        const RegistryCandidate *selected = nullptr;
        for (const auto &candidate : query.releases)
        {
          if (candidate.identity != *parsed.implicitStableRegistry || candidate.version.prerelease ||
              candidate.state == "yanked" || candidate.state == "revoked") continue;
          if (!selected || std::tie(selected->version.major, selected->version.minor, selected->version.patch) <
              std::tie(candidate.version.major, candidate.version.minor, candidate.version.patch))
            selected = &candidate;
        }
        if (!selected)
        {
          failure.code = NativeDependencyMutationCode::resolution_failure;
          failure.subject.clear();
          failure.notes = {"package: " + identity.publisher + '/' + identity.name,
                           "registry: " + identity.registry};
          const bool exists = std::any_of(query.releases.begin(), query.releases.end(),
            [&](const RegistryCandidate &candidate) { return candidate.identity == identity; });
          const bool hasStable = std::any_of(query.releases.begin(), query.releases.end(),
            [&](const RegistryCandidate &candidate) {
              return candidate.identity == identity && !candidate.version.prerelease;
            });
          failure.message = !exists ? "package not found" : !hasStable ?
            "package has only prerelease versions" :
            "no eligible stable release is available under the package lifecycle policy";
          return std::nullopt;
        }
        PackageRequirement requirement{parsed.implicitAlias,
          RegistryRequirement{*parsed.implicitStableRegistry, CompatibleVersion{selected->version}}};
        const auto valid = validate_native_project(NativeProject{1, "cli-check", std::nullopt, {}, {}, {requirement}});
        if (!valid.valid())
        {
          failure.message = valid.issues.front().message;
          return std::nullopt;
        }
        return requirement;
      }
      if (parsed.implicitDefaultBranch)
      {
        if (!gitDefaults)
        {
          failure.message = "Git default-branch discovery is unavailable";
          return std::nullopt;
        }
        const auto discovered = gitDefaults->discover_default_branch(*parsed.implicitDefaultBranch);
        if (!discovered.valid())
        {
          failure.message = discovered.diagnostic.empty() ? "Git default branch could not be determined" : discovered.diagnostic;
          return std::nullopt;
        }
        PackageRequirement requirement{parsed.implicitAlias,
          GitRequirement{parsed.implicitDefaultBranch->normalizedRepository, true,
            BranchRevision{*discovered.branch}}};
        const auto valid = validate_native_project(NativeProject{1, "cli-check", std::nullopt, {}, {}, {requirement}});
        if (!valid.valid())
        {
          failure.message = valid.issues.front().message;
          return std::nullopt;
        }
        return requirement;
      }
      failure.message = "add command did not produce a package requirement";
      return std::nullopt;
    }

    class NoMetadataSource final : public PackageMetadataSource
    {
    public:
      RegistryQueryResult registry_releases(const RegistryPackageIdentity &) override
      { return {false, {}, "metadata source must not be called for an empty remaining graph"}; }
      GitQueryResult resolve_git(const GitPackageIdentity &, const GitRevisionRequirement &) override
      { return {GitQueryStatus::failed, std::nullopt, "metadata source must not be called for an empty remaining graph"}; }
    };
  }

  PackageCommandParseResult<ParsedAddCommand> parse_native_add_arguments(
    const std::vector<std::string> &arguments)
  {
    if (arguments.empty()) return add_failure(PackageCommandParseCode::usage,
      "usage: vix add <publisher>/<package> [--version exact=<version>|compatible=<version>] [--registry <id>] | vix add <git-url> [--commit <oid>|--branch <name>|--tag <name>]");
    const auto &package = arguments.front();
    std::optional<std::string> registry;
    std::optional<std::string> constraint;
    std::optional<std::string> commit, branch, tag;
    for (std::size_t index = 1; index < arguments.size(); ++index)
    {
      const auto &flag = arguments[index];
      if (flag != "--registry" && flag != "--version" && flag != "--commit" &&
          flag != "--branch" && flag != "--tag")
        return add_failure(PackageCommandParseCode::usage, "unknown add option: " + flag);
      if (index + 1 == arguments.size() || arguments[index + 1].starts_with("--"))
        return add_failure(PackageCommandParseCode::usage, "missing value for " + flag);
      auto value = arguments[++index];
      auto *slot = flag == "--registry" ? &registry : flag == "--version" ? &constraint :
        flag == "--commit" ? &commit : flag == "--branch" ? &branch : &tag;
      if (*slot) return add_failure(PackageCommandParseCode::usage, "option supplied more than once: " + flag);
      *slot = std::move(value);
    }

    const auto slash = package.find('/');
    const bool registryShape = slash != std::string::npos && slash > 0 && slash + 1 < package.size() &&
      package.find('/', slash + 1) == std::string::npos && package.find("://") == std::string::npos &&
      package.find('@') == std::string::npos && package.find(':') == std::string::npos;
    if (registryShape)
    {
      if (commit || branch || tag)
        return add_failure(PackageCommandParseCode::usage, "Git revision options cannot be used with a Registry package");
      const auto publisher = package.substr(0, slash);
      const auto name = package.substr(slash + 1);
      const auto registryId = registry.value_or("vix");
      if (!valid_registry_id(registryId) || !valid_registry_name(publisher) || !valid_registry_name(name))
        return add_failure(PackageCommandParseCode::invalid_identity, "invalid Registry ID or publisher/package identity");
      const RegistryPackageIdentity identity{registryId, publisher, name};
      if (constraint)
      {
        const auto parsedConstraint = parse_version_requirement_constraint(*constraint);
        if (!parsedConstraint.valid())
          return add_failure(PackageCommandParseCode::invalid_constraint,
            parsedConstraint.issues.empty() ? "invalid version constraint" : parsedConstraint.issues.front().message);
        PackageRequirement requirement{name, RegistryRequirement{identity, *parsedConstraint.value}};
        const auto valid = validate_native_project(NativeProject{1, "cli-check", std::nullopt, {}, {}, {requirement}});
        if (!valid.valid())
          return add_failure(PackageCommandParseCode::invalid_identity, valid.issues.front().message);
        return {ParsedAddCommand{std::move(requirement), std::nullopt, std::nullopt, {}}, {}};
      }
      return {ParsedAddCommand{std::nullopt, identity, std::nullopt, name}, {}};
    }

    if (registry || constraint)
      return add_failure(PackageCommandParseCode::usage, "--registry and --version apply only to Registry packages");
    if (!valid_git_argument(package))
      return add_failure(PackageCommandParseCode::invalid_identity, "expected publisher/package or a supported Git repository URL");
    const auto revisionCount = static_cast<unsigned>(commit.has_value()) + static_cast<unsigned>(branch.has_value()) +
      static_cast<unsigned>(tag.has_value());
    if (revisionCount > 1)
      return add_failure(PackageCommandParseCode::invalid_revision, "Git add accepts at most one of --commit, --branch, or --tag");
    if (commit && ((commit->size() != 40 && commit->size() != 64) ||
        !std::all_of(commit->begin(), commit->end(), [](char value)
          { return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f'); })))
      return add_failure(PackageCommandParseCode::invalid_revision, "--commit requires a full lowercase Git object ID");
    if ((branch && branch->empty()) || (tag && tag->empty()))
      return add_failure(PackageCommandParseCode::invalid_revision, "Git branch/tag name must be non-empty");
    const auto alias = git_alias(package);
    if (!alias || !valid_package_alias(*alias))
      return add_failure(PackageCommandParseCode::invalid_identity, "Git repository URL does not produce a valid package alias");
    const GitPackageIdentity identity{package, true};
    if (revisionCount == 0)
      return {ParsedAddCommand{std::nullopt, std::nullopt, identity, *alias}, {}};
    GitRevisionRequirement revision = commit ? GitRevisionRequirement{CommitRevision{*commit}} :
      branch ? GitRevisionRequirement{BranchRevision{*branch}} : GitRevisionRequirement{TagRevision{*tag}};
    PackageRequirement requirement{*alias, GitRequirement{package, true, std::move(revision)}};
    const auto valid = validate_native_project(NativeProject{1, "cli-check", std::nullopt, {}, {}, {requirement}});
    if (!valid.valid()) return add_failure(PackageCommandParseCode::invalid_identity, valid.issues.front().message);
    return {ParsedAddCommand{std::move(requirement), std::nullopt, std::nullopt, {}}, {}};
  }

  PackageCommandParseResult<ParsedRemoveCommand> parse_native_remove_arguments(
    const std::vector<std::string> &arguments)
  {
    if (arguments.empty()) return remove_failure(PackageCommandParseCode::usage,
      "usage: vix remove <publisher>/<package> [--registry <id>] | vix remove <git-url>");
    std::optional<std::string> registry;
    if (arguments.size() == 3 && arguments[1] == "--registry") registry = arguments[2];
    else if (arguments.size() != 1)
      return remove_failure(PackageCommandParseCode::usage, "remove accepts only an optional --registry for Registry identities");
    const auto &package = arguments.front();
    const auto slash = package.find('/');
    const bool registryShape = slash != std::string::npos && slash > 0 && slash + 1 < package.size() &&
      package.find('/', slash + 1) == std::string::npos && package.find("://") == std::string::npos &&
      package.find('@') == std::string::npos && package.find(':') == std::string::npos;
    if (registryShape)
    {
      const auto id = registry.value_or("vix");
      const auto publisher = package.substr(0, slash), name = package.substr(slash + 1);
      if (!valid_registry_id(id) || !valid_registry_name(publisher) || !valid_registry_name(name))
        return remove_failure(PackageCommandParseCode::invalid_identity, "invalid Registry ID or publisher/package identity");
      return {ParsedRemoveCommand{PackageIdentity{RegistryPackageIdentity{id, publisher, name}}}, {}};
    }
    if (registry) return remove_failure(PackageCommandParseCode::usage, "--registry requires a Registry package identity");
    if (!valid_git_argument(package)) return remove_failure(PackageCommandParseCode::invalid_identity, "invalid Git repository URL");
    return {ParsedRemoveCommand{PackageIdentity{GitPackageIdentity{package, true}}}, {}};
  }

  PackageCommandParseResult<bool> parse_native_update_arguments(const std::vector<std::string> &arguments)
  {
    if (!arguments.empty()) return update_failure(PackageCommandParseCode::usage,
      "usage: vix update (updates all declared root requirements)");
    return {true, {}};
  }

  fs::path registry_runtime_configuration_path()
  {
    if (const auto overridePath = env_value("VIX_REGISTRY_CONFIG")) return fs::path{*overridePath};
    const auto configHome = env_value("XDG_CONFIG_HOME");
    if (configHome) return fs::path{*configHome} / "vix" / "registries.toml";
    const auto home = env_value("HOME");
    return home ? fs::path{*home} / ".config" / "vix" / "registries.toml" : fs::path{};
  }

  fs::path metadata_state_path()
  {
    return default_metadata_state_path();
  }

  RegistryRuntimeConfigurationResult load_registry_runtime_configuration(const fs::path &path)
  {
    RegistryRuntimeConfiguration configuration;
    if (path.empty() || !fs::exists(path)) return {std::move(configuration), {}};
    try
    {
      const auto document = toml::parse_file(path.string());
      strict_keys(document, {"format", "registry", "trusted-key", "recovery-key"}, "runtime Registry configuration");
      const auto format = document["format"].value<std::int64_t>();
      if (!format || *format != 1) throw std::runtime_error("registries.toml format must be 1");
      if (const auto *registryNode = document.get("registry"))
      {
        const auto *registries = registryNode->as_array();
        if (!registries) throw std::runtime_error("registry must be an array of tables");
        for (const auto &entry : *registries)
        {
          const auto *table = entry.as_table();
          if (!table) throw std::runtime_error("each registry entry must be a table");
          strict_keys(*table, {"id", "authority-id", "locations"}, "registry");
          RegistryDefinition definition;
          definition.id = node_string(required_node(*table, "id"), "registry.id");
          const auto authority = node_string(required_node(*table, "authority-id"), "registry.authority-id");
          const auto &locations = required_table<toml::array>(*table, "locations");
          if (locations.empty()) throw std::runtime_error("registry.locations must contain at least one location");
          for (const auto &location : locations)
          {
            const auto locationValue = location.value<std::string>();
            if (!locationValue || locationValue->empty())
              throw std::runtime_error("registry.locations[] must be a non-empty string");
            auto descriptor = *locationValue;
            if (!metadata_location(descriptor)) throw std::runtime_error("Registry locations must be valid https: or local file: bases");
            definition.locations.push_back({std::move(descriptor)});
          }
          configuration.authorities.push_back({definition.id, authority});
          configuration.registries.push_back(std::move(definition));
        }
      }
      if (const auto *keyNode = document.get("trusted-key"))
      {
        const auto *keys = keyNode->as_array();
        if (!keys) throw std::runtime_error("trusted-key must be an array of tables");
        for (const auto &entry : *keys)
        {
          const auto *table = entry.as_table();
          if (!table) throw std::runtime_error("each trusted-key entry must be a table");
          strict_keys(*table, {"authority-id", "key-id", "algorithm", "public-key"}, "trusted-key");
          const auto authority = node_string(required_node(*table, "authority-id"), "trusted-key.authority-id");
          RegistryMetadataTrustedKey key;
          key.keyId = node_string(required_node(*table, "key-id"), "trusted-key.key-id");
          const auto algorithm = node_string(required_node(*table, "algorithm"), "trusted-key.algorithm");
          key.publicKeyHex = node_string(required_node(*table, "public-key"), "trusted-key.public-key");
          if (algorithm != "ed25519") throw std::runtime_error("trusted-key.algorithm must be ed25519");
          if (key.publicKeyHex.size() != 64 || !std::all_of(key.publicKeyHex.begin(), key.publicKeyHex.end(),
              [](char value) { return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f'); }))
            throw std::runtime_error("trusted-key.public-key must be 64 lowercase hexadecimal characters");
          auto found = std::find_if(configuration.trustedKeys.begin(), configuration.trustedKeys.end(),
            [&](const auto &item) { return item.authorityId == authority; });
          if (found == configuration.trustedKeys.end())
          {
            configuration.trustedKeys.push_back({authority, {{key.keyId, key.publicKeyHex}}});
          }
          else
          {
            if (std::any_of(found->keys.begin(), found->keys.end(), [&](const auto &item) { return item.keyId == key.keyId; }))
              throw std::runtime_error("duplicate trusted authority/key ID pair");
            found->keys.push_back({std::move(key.keyId), std::move(key.publicKeyHex)});
          }
        }
      }
      if (const auto *recoveryNode = document.get("recovery-key"))
      {
        const auto *keys = recoveryNode->as_array();
        if (!keys) throw std::runtime_error("recovery-key must be an array of tables");
        for (const auto &entry : *keys)
        {
          const auto *table = entry.as_table();
          if (!table) throw std::runtime_error("each recovery-key entry must be a table");
          strict_keys(*table, {"authority-id", "algorithm", "public-key"}, "recovery-key");
          const auto authority = node_string(required_node(*table, "authority-id"), "recovery-key.authority-id");
          const auto algorithm = node_string(required_node(*table, "algorithm"), "recovery-key.algorithm");
          const auto publicKey = node_string(required_node(*table, "public-key"), "recovery-key.public-key");
          if (algorithm != "ed25519" || publicKey.size() != 64 ||
              !std::all_of(publicKey.begin(), publicKey.end(), [](char value)
                { return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f'); }))
            throw std::runtime_error("recovery-key must be an Ed25519 public key");
          auto found = std::find_if(configuration.trustedKeys.begin(), configuration.trustedKeys.end(),
            [&](const auto &item) { return item.authorityId == authority; });
          if (found == configuration.trustedKeys.end())
            configuration.trustedKeys.emplace_back(authority, std::vector<RegistryMetadataTrustedKey>{}, publicKey);
          else
          {
            if (!found->recoveryPublicKeyHex.empty()) throw std::runtime_error("duplicate recovery key for authority");
            found->recoveryPublicKeyHex = publicKey;
          }
        }
      }
      const auto registryBuild = build_registry_directory(configuration.registries);
      if (!registryBuild.valid()) throw std::runtime_error(registryBuild.issues.front().message);
      const auto authorityBuild = build_registry_authority_directory(configuration.authorities);
      if (!authorityBuild.valid()) throw std::runtime_error(authorityBuild.issues.front().message);
      return {std::move(configuration), {}};
    }
    catch (const std::exception &error)
    {
      return {std::nullopt, error.what()};
    }
  }

  RegistryRuntimeConfigurationResult load_active_registry_runtime_configuration()
  {
    auto result = load_registry_runtime_configuration(registry_runtime_configuration_path());
    if (!result.valid()) return result;
    auto &configuration = *result.configuration;
    const auto found = std::find_if(configuration.registries.begin(), configuration.registries.end(),
      [](const auto &entry) { return entry.id == "vix"; });
    if (found == configuration.registries.end())
    {
      configuration.registries.push_back({"vix", {{"https://api.registry.vixcpp.com"}}, {}});
      configuration.authorities.push_back({"vix", "vix-authority"});
      // The recovery key is distributed with the authenticated CLI. The
      // recovery-signed trust manifest authenticates rotating operational keys.
      const auto trusted = std::find_if(configuration.trustedKeys.begin(), configuration.trustedKeys.end(),
        [](const auto &entry) { return entry.authorityId == "vix-authority"; });
      if (trusted == configuration.trustedKeys.end())
        configuration.trustedKeys.emplace_back("vix-authority", std::vector<RegistryMetadataTrustedKey>{},
          "8e001c6edaa85d962ac5698a30b87e1fc9c20e03aa089a08cf9960f04bbd55dd");
    }
    return result;
  }

  struct OnlinePackageMetadataRuntime::Impl
  {
    RegistryDirectory registries;
    RegistryAuthorityDirectory authorities;
    Ed25519RegistryAuthorityVerifier verifier;
    RequestsRegistryHttpsRequestExecutor httpsExecutor;
    RequestsRegistryMetadataTransport transport;
    TransportRegistryObservationLocationSource observationSource;
    FilesystemMetadataStorage metadataStorage;
    NativeGitCommandRunner gitRunner;
    GitPackageMetadataSource gitSource;
    RegistryOnlinePackageMetadataSource registrySource;
    OnlinePackageMetadataSource onlineSource;

    Impl(RegistryDirectory registryDirectory, RegistryAuthorityDirectory authorityDirectory,
      std::vector<RegistryMetadataTrustedAuthority> keys, const fs::path &metadataRoot,
      const fs::path &gitRoot)
      : registries(std::move(registryDirectory)), authorities(std::move(authorityDirectory)),
        verifier(std::move(keys)), transport(httpsExecutor), observationSource(transport),
        metadataStorage(metadataRoot), gitSource(gitRoot, gitRunner),
        registrySource(registries, authorities, observationSource, verifier, metadataStorage, metadataStorage),
        onlineSource(registrySource, gitSource)
    {}
  };

  OnlinePackageMetadataRuntime::OnlinePackageMetadataRuntime(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl))
  {}
  OnlinePackageMetadataRuntime::~OnlinePackageMetadataRuntime() = default;
  OnlinePackageMetadataRuntime::OnlinePackageMetadataRuntime(OnlinePackageMetadataRuntime &&) noexcept = default;
  OnlinePackageMetadataRuntime &OnlinePackageMetadataRuntime::operator=(OnlinePackageMetadataRuntime &&) noexcept = default;

  std::unique_ptr<OnlinePackageMetadataRuntime> OnlinePackageMetadataRuntime::create(
    const RegistryRuntimeConfiguration &configuration, const fs::path &metadataRoot,
    const fs::path &gitWorkRoot, std::string &diagnostic)
  {
    const auto registryBuild = build_registry_directory(configuration.registries);
    if (!registryBuild.valid())
    { diagnostic = registryBuild.issues.front().message; return nullptr; }
    const auto authorityBuild = build_registry_authority_directory(configuration.authorities);
    if (!authorityBuild.valid())
    { diagnostic = authorityBuild.issues.front().message; return nullptr; }
    try
    {
      auto impl = std::make_unique<Impl>(std::move(*registryBuild.value), std::move(*authorityBuild.value),
        configuration.trustedKeys, metadataRoot, gitWorkRoot);
      return std::unique_ptr<OnlinePackageMetadataRuntime>{new OnlinePackageMetadataRuntime{std::move(impl)}};
    }
    catch (const std::exception &error)
    { diagnostic = error.what(); return nullptr; }
  }

  PackageMetadataSource &OnlinePackageMetadataRuntime::source() noexcept { return impl_->onlineSource; }
  bool OnlinePackageMetadataRuntime::has_registry(std::string_view registryId) const noexcept
  { return impl_->registries.find(registryId) != nullptr; }
  GitDefaultBranchResult OnlinePackageMetadataRuntime::discover_default_branch(
    const GitPackageIdentity &identity)
  { return impl_->gitSource.discover_default_branch(identity); }

  int run_native_add_command_with_source(const std::vector<std::string> &arguments,
    const fs::path &workingDirectory, PackageMetadataSource &source, GitDefaultBranchSource *gitDefaults)
  {
    const auto parsed = parse_native_add_arguments(arguments);
    if (!parsed.valid()) return report_parse_issue(parsed.issues.front());
    {
      util::ProjectMutationLock recovery(workingDirectory);
      if (!recovery.acquired())
      {
        style::error(recovery.error(), diagnostics::Category::package);
        return 1;
      }
    }
    const auto manifest = workingDirectory / "vix.toml";
    if (!fs::is_regular_file(manifest))
    { style::error("native-project-required (vix.toml not found)", diagnostics::Category::manifest); return 1; }
    const auto project = parse_native_manifest_file(manifest);
    if (!project.valid())
    { diagnostics::present_diagnostic(diagnostics::from_parse_issue(project.issues.front()), diagnostics::Category::manifest, std::cerr); return 1; }
    util::OperationProgress progress{"Resolving dependency"};
    NativeDependencyMutationIssue inferenceIssue;
    std::optional<PackageRequirement> requirement;
    for (const auto &existing : project.value->packages)
    {
      if (existing.alias != parsed.value->implicitAlias) continue;
      if (parsed.value->implicitStableRegistry)
      {
        const auto *registry = std::get_if<RegistryRequirement>(&existing.source);
        if (registry && registry->identity == *parsed.value->implicitStableRegistry)
          requirement = existing;
      }
      if (parsed.value->implicitDefaultBranch)
      {
        const auto *git = std::get_if<GitRequirement>(&existing.source);
        if (git && git->normalizedRepository == parsed.value->implicitDefaultBranch->normalizedRepository)
          requirement = existing;
      }
    }
    if (!requirement)
      requirement = infer_add_requirement(*parsed.value, source, gitDefaults, inferenceIssue);
    if (!requirement)
    { progress.finish(); diagnostics::present_diagnostic(
        diagnostics::from_mutation_issue(inferenceIssue), diagnostics::Category::package,
        std::cerr); return 1; }
    NativeDependencyMutationService service{workingDirectory, source};
    auto result = service.add(std::move(*requirement));
    progress.finish();
    return report_mutation_result(result);
  }

  int run_native_remove_command_with_source(const std::vector<std::string> &arguments,
    const fs::path &workingDirectory, PackageMetadataSource &source)
  {
    const auto parsed = parse_native_remove_arguments(arguments);
    if (!parsed.valid()) return report_parse_issue(parsed.issues.front());
    {
      util::ProjectMutationLock recovery(workingDirectory);
      if (!recovery.acquired())
      {
        style::error(recovery.error(), diagnostics::Category::package);
        return 1;
      }
    }
    const auto manifest = workingDirectory / "vix.toml";
    if (!fs::is_regular_file(manifest))
    { style::error("native-project-required (vix.toml not found)", diagnostics::Category::manifest); return 1; }
    const auto project = parse_native_manifest_file(manifest);
    if (!project.valid())
    { diagnostics::present_diagnostic(diagnostics::from_parse_issue(project.issues.front()), diagnostics::Category::manifest, std::cerr); return 1; }
    NativeDependencyMutationService service{workingDirectory, source};
    util::OperationProgress progress{"Removing dependency"};
    auto result = service.remove_identity(parsed.value->identity);
    progress.finish();
    return report_mutation_result(result);
  }

  int run_native_update_command_with_source(const std::vector<std::string> &arguments,
    const fs::path &workingDirectory, PackageMetadataSource &source)
  {
    const auto parsed = parse_native_update_arguments(arguments);
    if (!parsed.valid()) return report_parse_issue(parsed.issues.front());
    {
      util::ProjectMutationLock recovery(workingDirectory);
      if (!recovery.acquired())
      {
        style::error(recovery.error(), diagnostics::Category::package);
        return 1;
      }
    }
    const auto manifest = workingDirectory / "vix.toml";
    if (!fs::is_regular_file(manifest))
    { style::error("native-project-required (vix.toml not found)", diagnostics::Category::manifest); return 1; }
    const auto project = parse_native_manifest_file(manifest);
    if (!project.valid())
    { diagnostics::present_diagnostic(diagnostics::from_parse_issue(project.issues.front()), diagnostics::Category::manifest, std::cerr); return 1; }
    NativeDependencyMutationService service{workingDirectory, source};
    util::OperationProgress progress{"Updating dependencies"};
    auto result = service.update();
    progress.finish();
    return report_mutation_result(result);
  }

  int run_native_add_command(const std::vector<std::string> &arguments, const fs::path &workingDirectory)
  {
    const auto parsed = parse_native_add_arguments(arguments);
    if (!parsed.valid()) return report_parse_issue(parsed.issues.front());
    {
      util::ProjectMutationLock recovery(workingDirectory);
      if (!recovery.acquired())
      {
        style::error(recovery.error(), diagnostics::Category::package);
        return 1;
      }
    }
    const auto manifest = workingDirectory / "vix.toml";
    if (!fs::is_regular_file(manifest))
    { style::error("native-project-required (vix.toml not found)", diagnostics::Category::manifest); return 1; }
    const auto project = parse_native_manifest_file(manifest);
    if (!project.valid())
    { diagnostics::present_diagnostic(diagnostics::from_parse_issue(project.issues.front()), diagnostics::Category::manifest, std::cerr); return 1; }
    DeferredMetadata runtime;
    return run_native_add_command_with_source(arguments, workingDirectory, runtime, &runtime);
  }

  int run_native_remove_command(const std::vector<std::string> &arguments, const fs::path &workingDirectory)
  {
    const auto parsed = parse_native_remove_arguments(arguments);
    if (!parsed.valid()) return report_parse_issue(parsed.issues.front());
    {
      util::ProjectMutationLock recovery(workingDirectory);
      if (!recovery.acquired())
      {
        style::error(recovery.error(), diagnostics::Category::package);
        return 1;
      }
    }
    const auto manifest = workingDirectory / "vix.toml";
    if (!fs::is_regular_file(manifest))
    { style::error("native-project-required (vix.toml not found)", diagnostics::Category::manifest); return 1; }
    const auto currentProject = parse_native_manifest_file(manifest);
    if (!currentProject.valid())
    {
      NoMetadataSource noMetadata;
      NativeDependencyMutationService service{workingDirectory, noMetadata};
      return report_mutation_result(service.remove_identity(parsed.value->identity));
    }
    const auto target = std::find_if(currentProject.value->packages.begin(), currentProject.value->packages.end(),
      [&](const auto &requirement) { return requirement_matches_identity(requirement, parsed.value->identity); });
    if (target == currentProject.value->packages.end())
    {
      NoMetadataSource noMetadata;
      NativeDependencyMutationService service{workingDirectory, noMetadata};
      return report_mutation_result(service.remove_identity(parsed.value->identity));
    }
    if (currentProject.value->packages.size() == 1)
    {
      NoMetadataSource noMetadata;
      NativeDependencyMutationService service{workingDirectory, noMetadata};
      return report_mutation_result(service.remove_identity(parsed.value->identity));
    }
    DeferredMetadata runtime;
    return run_native_remove_command_with_source(arguments, workingDirectory, runtime);
  }

  int run_native_update_command(const std::vector<std::string> &arguments, const fs::path &workingDirectory)
  {
    const auto parsed = parse_native_update_arguments(arguments);
    if (!parsed.valid()) return report_parse_issue(parsed.issues.front());
    {
      util::ProjectMutationLock recovery(workingDirectory);
      if (!recovery.acquired())
      {
        style::error(recovery.error(), diagnostics::Category::package);
        return 1;
      }
    }
    const auto manifest = workingDirectory / "vix.toml";
    if (!fs::is_regular_file(manifest))
    { style::error("native-project-required (vix.toml not found)", diagnostics::Category::manifest); return 1; }
    const auto project = parse_native_manifest_file(manifest);
    if (!project.valid())
    { diagnostics::present_diagnostic(diagnostics::from_parse_issue(project.issues.front()), diagnostics::Category::manifest, std::cerr); return 1; }
    if (project.value->packages.empty())
    {
      NoMetadataSource noMetadata;
      NativeDependencyMutationService service{workingDirectory, noMetadata};
      return report_mutation_result(service.update());
    }
    DeferredMetadata runtime;
    return run_native_update_command_with_source(arguments, workingDirectory, runtime);
  }
}
