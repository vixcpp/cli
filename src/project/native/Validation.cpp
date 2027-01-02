#include <vix/engine/NativeValidation.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/cli/project/native/Validation.hpp>
#include <vix/cli/project/native/SdkComponentContract.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/cli/util/Utf8.hpp>

#include <algorithm>
#include <cctype>
#include <functional>
#include <set>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace vix::cli::project::native
{
  namespace
  {
    bool valid_metadata_url(std::string_view value)
    {
      if (value.size() > 2048 || (!value.starts_with("https://") && !value.starts_with("http://"))) return false;
      const auto authority = value.substr(value.find("://") + 3);
      const auto end = authority.find_first_of("/?#");
      const auto host = authority.substr(0, end);
      if (host.empty() || host.find('@') != host.npos || host.front() == '.' || host.back() == '.' ||
          host.find("..") != host.npos) return false;
      auto hostname = host;
      if (hostname.front() == '[')
      {
        const auto bracket = hostname.find(']');
        if (bracket == hostname.npos || bracket < 2) return false;
        hostname = hostname.substr(bracket + 1);
        if (!hostname.empty() && hostname.front() != ':') return false;
      }
      else
      {
        const auto colon = hostname.find(':');
        if (colon != hostname.npos) hostname = hostname.substr(0, colon);
        if (hostname.empty() || !std::all_of(hostname.begin(), hostname.end(), [](unsigned char c)
            { return std::isalnum(c) || c == '.' || c == '-'; })) return false;
      }
      const auto port_start = host.front() == '[' ? host.find(']') + 1 : hostname.size();
      if (port_start < host.size())
      {
        auto port = host.substr(port_start);
        if (port.empty() || port.front() != ':' || port.size() < 2 || port.size() > 6 ||
            !std::all_of(port.begin() + 1, port.end(), [](char c) { return c >= '0' && c <= '9'; }))
          return false;
        unsigned number = 0;
        for (std::size_t i = 1; i < port.size(); ++i) number = number * 10 + static_cast<unsigned>(port[i] - '0');
        if (number == 0 || number > 65535) return false;
      }
      for (const char character : value)
      {
        const auto c = static_cast<unsigned char>(character);
        if (c <= 0x20 || c == 0x7f || c == '\\' || c == '<' || c == '>') return false;
      }
      return true;
    }

    bool valid_spdx_expression(std::string_view value)
    {
      if (value.empty() || value.size() > 256) return false;
      std::size_t pos = 0;
      auto spaces = [&] { while (pos < value.size() && value[pos] == ' ') ++pos; };
      auto token = [&]() -> std::string_view
      {
        spaces();
        const auto start = pos;
        while (pos < value.size() && value[pos] != ' ' && value[pos] != '(' && value[pos] != ')') ++pos;
        return value.substr(start, pos - start);
      };
      auto identifier = [](std::string_view item)
      {
        if (item.empty() || item == "AND" || item == "OR" || item == "WITH") return false;
        for (const char character : item)
        {
          const auto c = static_cast<unsigned char>(character);
          if (!(std::isalnum(c) || c == '-' || c == '.' || c == '+' || c == ':')) return false;
        }
        return std::isalnum(static_cast<unsigned char>(item.front())) != 0;
      };
      std::function<bool(unsigned)> expression;
      expression = [&](unsigned depth) -> bool
      {
        if (depth > 16) return false;
        spaces();
        if (pos < value.size() && value[pos] == '(')
        {
          ++pos;
          if (!expression(depth + 1)) return false;
          spaces();
          if (pos == value.size() || value[pos++] != ')') return false;
        }
        else
        {
          if (!identifier(token())) return false;
          const auto before = pos;
          auto next = token();
          if (next == "WITH") { if (!identifier(token())) return false; }
          else pos = before;
        }
        while (true)
        {
          const auto before = pos;
          const auto op = token();
          if (op != "AND" && op != "OR") { pos = before; return true; }
          spaces();
          if (pos < value.size() && value[pos] == '(')
          {
            ++pos;
            if (!expression(depth + 1)) return false;
            spaces();
            if (pos == value.size() || value[pos++] != ')') return false;
          }
          else
          {
            if (!identifier(token())) return false;
            const auto after_id = pos;
            if (token() == "WITH") { if (!identifier(token())) return false; }
            else pos = after_id;
          }
        }
      };
      if (!expression(0)) return false;
      spaces();
      return pos == value.size();
    }
    void add(ValidationResult &result, ValidationCode code, std::string subject, std::string message)
    {
      result.issues.push_back(ValidationIssue{code, std::move(subject), std::move(message), std::nullopt});
    }

    bool alnum(char c) noexcept
    {
      return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    }

    bool lower_alnum(char c) noexcept
    {
      return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    }

    bool valid_dashed_identifier(std::string_view value) noexcept
    {
      if (value.empty() || !lower_alnum(value.front()) || !lower_alnum(value.back())) return false;
      bool previousHyphen = false;
      for (char c : value)
      {
        if (c == '-')
        {
          if (previousHyphen) return false;
          previousHyphen = true;
        }
        else
        {
          if (!lower_alnum(c)) return false;
          previousHyphen = false;
        }
      }
      return true;
    }

    bool valid_registry(std::string_view value) noexcept
    {
      if (value.empty()) return false;
      std::size_t begin = 0;
      while (begin < value.size())
      {
        const auto end = value.find('.', begin);
        const auto segment = value.substr(begin, end == std::string_view::npos ? value.size() - begin : end - begin);
        if (!valid_dashed_identifier(segment)) return false;
        if (end == std::string_view::npos) return true;
        begin = end + 1;
        if (begin == value.size()) return false;
      }
      return false;
    }

    bool valid_version_string_part(std::string_view s, bool numeric)
    {
      if (s.empty()) return false;
      if (numeric && s.size() > 1 && s.front() == '0') return false;
      for (char c : s)
        if (!alnum(c) && c != '-') return false;
      return true;
    }

    bool valid_prerelease(std::string_view text) noexcept
    {
      if (text.empty()) return false;
      std::size_t begin = 0;
      while (begin < text.size())
      {
        const auto end = text.find('.', begin);
        auto part = text.substr(begin, end == std::string_view::npos ? text.size() - begin : end - begin);
        bool numeric = true;
        for (char c : part) if (c < '0' || c > '9') numeric = false;
        if (!valid_version_string_part(part, numeric)) return false;
        if (end == std::string_view::npos) return true;
        begin = end + 1;
        if (begin == text.size()) return false;
      }
      return false;
    }

    bool valid_version(const Version &version) noexcept
    {
      return !version.prerelease || valid_prerelease(*version.prerelease);
    }

    bool valid_commit(std::string_view value) noexcept;

    void validate_version_requirement(const VersionRequirement &requirement,
                                      ValidationResult &result,
                                      const std::string &subject)
    {
      std::visit([&](const auto &mode)
      {
        if (!valid_version(mode.version))
          add(result, ValidationCode::invalid_requirement, subject, "invalid semantic version");
        using Mode = std::decay_t<decltype(mode)>;
        if constexpr (std::is_same_v<Mode, CompatibleVersion>)
          if (mode.version.prerelease)
            add(result, ValidationCode::invalid_requirement, subject, "compatible requirements must use a stable version");
      }, requirement);
    }

    void validate_requirement(const PackageRequirement &requirement,
                              ValidationResult &result,
                              const std::string &scope)
    {
      const std::string subject = scope + "." + requirement.alias;
      if (!valid_package_alias(requirement.alias))
        add(result, ValidationCode::invalid_package_alias, subject, "package alias must be lowercase ASCII alphanumeric words separated by single hyphens");
      std::visit([&](const auto &source)
      {
        using Source = std::decay_t<decltype(source)>;
        if constexpr (std::is_same_v<Source, RegistryRequirement>)
        {
          if (!valid_registry_id(source.identity.registry) ||
              !valid_registry_name(source.identity.publisher) ||
              !valid_registry_name(source.identity.name))
            add(result, ValidationCode::invalid_package_identity, subject, "invalid registry package identity");
          validate_version_requirement(source.version, result, subject);
        }
        else
        {
          if (!valid_git_repository_identity(source.normalizedRepository) || !source.repositoryRoot)
            add(result, ValidationCode::invalid_package_identity, subject, "Git requirement must identify a repository-root package");
          std::visit([&](const auto &revision)
          {
            if (revision.value.empty())
              add(result, ValidationCode::invalid_requirement, subject, "Git revision requirement must be nonempty");
            using Revision = std::decay_t<decltype(revision)>;
            if constexpr (std::is_same_v<Revision, CommitRevision>)
            {
              if (!valid_commit(revision.value)) add(result, ValidationCode::invalid_requirement, subject, "Git commit must be 40- or 64-character lowercase hexadecimal");
            }
          }, source.revision);
        }
      }, requirement.source);
    }

    bool valid_structural_digest(std::string_view value)
    {
      if (!value.starts_with("sha256:") || value.size() != 71) return false;
      return std::all_of(value.begin() + 7, value.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
    }

    bool valid_content_digest(std::string_view value)
    {
      const auto separator = value.find(':');
      if (separator == std::string_view::npos) return false;
      const auto algorithm = value.substr(0, separator);
      const auto hex = value.substr(separator + 1);
      const bool algorithmValid = !algorithm.empty() && std::all_of(algorithm.begin(), algorithm.end(), [](char c)
      {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
      });
      const std::size_t expected = algorithm == "sha256" ? 64 : algorithm == "sha512" ? 128 : 0;
      return algorithmValid && !hex.empty() && hex.size() % 2 == 0 && (expected == 0 || hex.size() == expected) &&
        std::all_of(hex.begin(), hex.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
    }

    bool valid_commit(std::string_view value) noexcept
    {
      return (value.size() == 40 || value.size() == 64) &&
        std::all_of(value.begin(), value.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
    }

    bool version_satisfies(const Version &resolved, const VersionRequirement &requirement)
    {
      return std::visit([&](const auto &mode)
      {
        using Mode = std::decay_t<decltype(mode)>;
        if constexpr (std::is_same_v<Mode, ExactVersion>)
          return resolved == mode.version;
        else
        {
          if (resolved.prerelease || mode.version.prerelease) return false;
          const auto &base = mode.version;
          if (resolved.major != base.major ||
              std::tie(resolved.major, resolved.minor, resolved.patch) < std::tie(base.major, base.minor, base.patch)) return false;
          if (base.major != 0) return true;
          if (base.minor != 0) return resolved.minor == base.minor;
          return resolved.minor == 0 && resolved.patch == base.patch;
        }
      }, requirement);
    }

    bool path_is_inside(const std::string &path, const std::string &root)
    {
      return path == root || (path.size() > root.size() && path.compare(0, root.size(), root) == 0 && path[root.size()] == '/');
    }

    bool path_overlaps(const std::string &a, const std::string &b)
    {
      return path_is_inside(a, b) || path_is_inside(b, a);
    }

    ValidationResult adapt_native_validation(const vix::engine::native::ProjectValidationResult &native)
    {
      ValidationResult result;
      for (const auto &issue : native.issues)
      {
        ValidationCode code = ValidationCode::invalid_project_name;
        switch (issue.code)
        {
        case vix::engine::native::ProjectValidationCode::unsupported_format: code = ValidationCode::unsupported_format; break;
        case vix::engine::native::ProjectValidationCode::invalid_project_name: code = ValidationCode::invalid_project_name; break;
        case vix::engine::native::ProjectValidationCode::invalid_target_name: code = ValidationCode::invalid_target_name; break;
        case vix::engine::native::ProjectValidationCode::invalid_target_kind_semantics: code = ValidationCode::invalid_target_kind_semantics; break;
        case vix::engine::native::ProjectValidationCode::duplicate_target: code = ValidationCode::duplicate_target; break;
        case vix::engine::native::ProjectValidationCode::invalid_target_sources: code = ValidationCode::invalid_target_sources; break;
        case vix::engine::native::ProjectValidationCode::duplicate_source: code = ValidationCode::duplicate_source; break;
        case vix::engine::native::ProjectValidationCode::invalid_path: code = ValidationCode::invalid_path; break;
        case vix::engine::native::ProjectValidationCode::invalid_cxx_standard: code = ValidationCode::invalid_cxx_standard; break;
        case vix::engine::native::ProjectValidationCode::invalid_c_standard: code = ValidationCode::invalid_c_standard; break;
        case vix::engine::native::ProjectValidationCode::invalid_language: code = ValidationCode::invalid_language; break;
        case vix::engine::native::ProjectValidationCode::invalid_visibility: code = ValidationCode::invalid_visibility; break;
        case vix::engine::native::ProjectValidationCode::invalid_compile_definition: code = ValidationCode::invalid_compile_definition; break;
        case vix::engine::native::ProjectValidationCode::unknown_target: code = ValidationCode::unknown_target; break;
        case vix::engine::native::ProjectValidationCode::self_dependency: code = ValidationCode::self_dependency; break;
        case vix::engine::native::ProjectValidationCode::target_cycle: code = ValidationCode::target_cycle; break;
        case vix::engine::native::ProjectValidationCode::invalid_test: code = ValidationCode::invalid_test; break;
        case vix::engine::native::ProjectValidationCode::invalid_requirement: code = ValidationCode::invalid_requirement; break;
        case vix::engine::native::ProjectValidationCode::invalid_workspace_member: code = ValidationCode::invalid_workspace_member; break;
        case vix::engine::native::ProjectValidationCode::invalid_local_use: code = ValidationCode::invalid_local_use; break;
        case vix::engine::native::ProjectValidationCode::invalid_imported_target: code = ValidationCode::invalid_imported_target; break;
        case vix::engine::native::ProjectValidationCode::invalid_system_requirement: code = ValidationCode::invalid_system_requirement; break;
        case vix::engine::native::ProjectValidationCode::invalid_compile_requirement: code = ValidationCode::invalid_compile_requirement; break;
        case vix::engine::native::ProjectValidationCode::invalid_configured_header: code = ValidationCode::invalid_configured_header; break;
        case vix::engine::native::ProjectValidationCode::invalid_configured_source: code = ValidationCode::invalid_target_sources; break;
        case vix::engine::native::ProjectValidationCode::invalid_source_condition: code = ValidationCode::invalid_source_condition; break;
        case vix::engine::native::ProjectValidationCode::invalid_generator: code = ValidationCode::invalid_generator; break;
        case vix::engine::native::ProjectValidationCode::invalid_feature: code = ValidationCode::invalid_feature; break;
        }
        add(result, code, issue.subject, issue.message);
      }
      return result;
    }
  } // namespace

  std::string_view to_string(ValidationCode code) noexcept
  {
    switch (code)
    {
    case ValidationCode::unsupported_format: return "unsupported_format";
    case ValidationCode::invalid_project_name: return "invalid_project_name";
    case ValidationCode::invalid_target_name: return "invalid_target_name";
    case ValidationCode::invalid_target_kind_semantics: return "invalid_target_kind_semantics";
    case ValidationCode::duplicate_target: return "duplicate_target";
    case ValidationCode::invalid_target_sources: return "invalid_target_sources";
    case ValidationCode::duplicate_source: return "duplicate_source";
    case ValidationCode::invalid_path: return "invalid_path";
    case ValidationCode::invalid_cxx_standard: return "invalid_cxx_standard";
    case ValidationCode::invalid_c_standard: return "invalid_c_standard";
    case ValidationCode::invalid_language: return "invalid_language";
    case ValidationCode::invalid_visibility: return "invalid_visibility";
    case ValidationCode::invalid_compile_definition: return "invalid_compile_definition";
    case ValidationCode::unknown_target: return "unknown_target";
    case ValidationCode::self_dependency: return "self_dependency";
    case ValidationCode::target_cycle: return "target_cycle";
    case ValidationCode::invalid_test: return "invalid_test";
    case ValidationCode::duplicate_package_alias: return "duplicate_package_alias";
    case ValidationCode::invalid_package_alias: return "invalid_package_alias";
    case ValidationCode::invalid_package_identity: return "invalid_package_identity";
    case ValidationCode::invalid_requirement: return "invalid_requirement";
    case ValidationCode::invalid_workspace_member: return "invalid_workspace_member";
    case ValidationCode::invalid_local_use: return "invalid_local_use";
    case ValidationCode::unknown_package_alias: return "unknown_package_alias";
    case ValidationCode::duplicate_package_use: return "duplicate_package_use";
    case ValidationCode::invalid_package_contract: return "invalid_package_contract";
    case ValidationCode::duplicate_export: return "duplicate_export";
    case ValidationCode::invalid_include_root: return "invalid_include_root";
    case ValidationCode::invalid_export_mapping: return "invalid_export_mapping";
    case ValidationCode::unknown_lock_node: return "unknown_lock_node";
    case ValidationCode::duplicate_lock_root: return "duplicate_lock_root";
    case ValidationCode::duplicate_lock_node: return "duplicate_lock_node";
    case ValidationCode::duplicate_dependency_alias: return "duplicate_dependency_alias";
    case ValidationCode::malformed_digest: return "malformed_digest";
    case ValidationCode::lock_cycle: return "lock_cycle";
    case ValidationCode::noncanonical_empty_lock: return "noncanonical_empty_lock";
    case ValidationCode::invalid_imported_target: return "invalid_imported_target";
    case ValidationCode::invalid_system_requirement: return "invalid_system_requirement";
    case ValidationCode::invalid_compile_requirement: return "invalid_compile_requirement";
    case ValidationCode::invalid_configured_header: return "invalid_configured_header";
    case ValidationCode::invalid_source_condition: return "invalid_source_condition";
    case ValidationCode::invalid_generator: return "invalid_generator";
    case ValidationCode::invalid_feature: return "invalid_feature";
    }
    return "unknown_validation_error";
  }

  bool valid_package_alias(std::string_view value) noexcept { return valid_dashed_identifier(value); }
  bool valid_registry_id(std::string_view value) noexcept { return valid_registry(value); }
  bool valid_registry_name(std::string_view value) noexcept { return valid_dashed_identifier(value); }
  bool valid_semver(const Version &version) noexcept { return valid_version(version); }
  bool valid_package_content_digest(std::string_view value) noexcept { return valid_content_digest(value); }
  bool valid_requirement(const VersionRequirement &requirement) noexcept
  {
    return std::visit([](const auto &mode)
    {
      using Mode = std::decay_t<decltype(mode)>;
      return valid_version(mode.version) && (!std::is_same_v<Mode, CompatibleVersion> || !mode.version.prerelease);
    }, requirement);
  }

  std::string normalize_project_relative_path(std::string_view input)
  { return vix::engine::native::normalize_project_relative_path(input); }

  bool valid_git_repository_identity(std::string_view repository) noexcept
  {
    if (repository.empty() || repository.front() == '-' ||
        std::any_of(repository.begin(), repository.end(), [](unsigned char byte) { return byte < 32 || byte == 127; }))
      return false;
    const auto separator = repository.find("://");
    // A declared absolute filesystem locator is passed literally to Git. It
    // is not URI syntax: spaces and Unicode must not invalidate its lock ID.
    // URI userinfo/query restrictions below remain unchanged. No I/O occurs.
    if (separator == repository.npos && util::valid_utf8(repository))
    {
      try { if (util::native_path_from_text(repository).is_absolute()) return true; }
      catch (...) { return false; }
    }
    if (repository.find_first_of(" ?#") != repository.npos) return false;
    if (separator == repository.npos)
    {
      const auto at = repository.find('@');
      return at == repository.npos || repository.substr(0, at).find(':') == repository.npos;
    }
    const auto start = separator + 3;
    const auto end = repository.find('/', start);
    const auto authority =
        repository.substr(start, end == repository.npos ? repository.size() - start : end - start);
    // Local absolute file URLs are already valid locked Git identities. Keep
    // resolver and install validation consistent without admitting URL userinfo.
    if (authority.empty())
      return repository.substr(0, separator) == "file" && end == start &&
             repository.size() > start + 1 && repository[start + 1] != '/';
    const auto at = authority.find('@');
    if (at == authority.npos)
      return true;
    // SSH usernames identify an account, unlike HTTP userinfo tokens/passwords.
    return repository.substr(0, separator) == "ssh" && at != 0 && at + 1 < authority.size() &&
           authority.substr(0, at).find(':') == authority.npos &&
           authority.find('@', at + 1) == authority.npos;
  }

  ValidationResult validate_native_project(const NativeProject &project)
  {
    auto result = adapt_native_validation(vix::engine::native::validate_native_project(project));
    for (const auto &target : project.targets)
      for (const auto &requirement : target.sdkRequirements)
        if (!requirement.component.empty() &&
            std::all_of(requirement.component.begin(), requirement.component.end(),
                [](unsigned char c) { return std::isalnum(c) || c == '_'; }) &&
            !find_sdk_component(requirement.component))
          add(result, ValidationCode::invalid_requirement, target.name,
              "unknown SDK component: " + requirement.component);
    std::unordered_set<std::string> packageAliases;
    for (const auto &package : project.packages)
    {
      validate_requirement(package, result, "project.packages");
      if (!packageAliases.insert(package.alias).second)
        add(result, ValidationCode::duplicate_package_alias, package.alias, "package aliases must be unique in the project");
    }
    for (const auto &target : project.targets)
    {
      std::set<std::pair<std::string, std::string>> packageReferences;
      for (const auto &use : target.packageUses)
      {
        if (!packageAliases.contains(use.requirementAlias))
          add(result, ValidationCode::unknown_package_alias, target.name, "unknown package requirement alias: " + use.requirementAlias);
        if (!valid_package_alias(use.exportName))
          add(result, ValidationCode::invalid_package_contract, target.name, "package export name is invalid");
        const auto reference = std::make_pair(use.requirementAlias, use.exportName);
        if (!packageReferences.insert(reference).second)
          add(result, ValidationCode::duplicate_package_use, target.name, "package export may be used only once per target; conflicting visibilities are not merged");
      }
    }
    return result;
  }

  ValidationResult validate_native_project_paths(const NativeProject &project,
                                                 const std::filesystem::path &projectRoot,
                                                 bool requireExistingSources,
                                                 const vix::engine::native::NativeSourcePlatform *platform,
                                                 ConditionalInputAvailability conditional)
  {
    return adapt_native_validation(vix::engine::native::validate_native_project_paths(
        project, projectRoot, requireExistingSources, platform, conditional));
  }

  ValidationResult validate_native_build_paths(const NativeProject &project,
                                               const std::filesystem::path &projectRoot,
                                               const vix::engine::native::NativeSourcePlatform *platform,
                                               ConditionalInputAvailability conditional)
  {
    return adapt_native_validation(vix::engine::native::validate_native_build_paths(project, projectRoot, platform, conditional));
  }

  ValidationResult validate_package_contract(const PackageContract &contract)
  {
    ValidationResult result;
    if (contract.format != 1) add(result, ValidationCode::unsupported_format, "format", "package contract format must be 1");
    std::visit([&](const auto &identity)
    {
      using Identity = std::decay_t<decltype(identity)>;
      if constexpr (std::is_same_v<Identity, RegistryPackageContractIdentity>)
      {
        const auto &id = identity.identity;
        if (!valid_registry_id(id.registry) || !valid_registry_name(id.publisher) || !valid_registry_name(id.name) || !valid_version(identity.version))
          add(result, ValidationCode::invalid_package_identity, "package", "invalid registry identity or release version");
      }
      else
        (void)identity;
    }, contract.identity);
    const auto &metadata = contract.metadata;
    if (metadata.description && (metadata.description->empty() || metadata.description->size() > 240 ||
        metadata.description->find_first_of("\r\n\0", 0, 3) != std::string::npos))
      add(result, ValidationCode::invalid_package_contract, "package.description", "description must be one line of at most 240 bytes");
    if (metadata.license && !valid_spdx_expression(*metadata.license))
      add(result, ValidationCode::invalid_package_contract, "package.license", "invalid SPDX license expression syntax");
    if (metadata.repository && !valid_metadata_url(*metadata.repository))
      add(result, ValidationCode::invalid_package_contract, "package.repository", "repository must be an HTTP or HTTPS URL without credentials");
    if (metadata.homepage && !valid_metadata_url(*metadata.homepage))
      add(result, ValidationCode::invalid_package_contract, "package.homepage", "homepage must be an HTTP or HTTPS URL without credentials");
    if (metadata.keywords.size() > 12)
      add(result, ValidationCode::invalid_package_contract, "package.keywords", "at most 12 keywords are allowed");
    std::unordered_set<std::string> keywords;
    for (const auto &keyword : metadata.keywords)
    {
      if (keyword.empty() || keyword.size() > 32 || !std::all_of(keyword.begin(), keyword.end(),
          [](unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; }) ||
          !keywords.insert(keyword).second)
        add(result, ValidationCode::invalid_package_contract, "package.keywords", "keywords must be unique lowercase identifiers of at most 32 bytes");
    }
    std::unordered_set<std::string> aliases;
    for (const auto &package : contract.packages)
    {
      validate_requirement(package, result, "package.packages");
      if (!aliases.insert(package.alias).second)
        add(result, ValidationCode::duplicate_package_alias, package.alias, "package-local aliases must be unique");
    }
    if (contract.exports.empty()) add(result, ValidationCode::invalid_package_contract, "exports", "package contract must declare at least one export");
    std::unordered_set<std::string> exportNames;
    for (const auto &exported : contract.exports)
    {
      if (!valid_package_alias(exported.name)) add(result, ValidationCode::invalid_package_contract, exported.name, "export name must be a valid lowercase ASCII identifier");
      if (!exportNames.insert(exported.name).second) add(result, ValidationCode::duplicate_export, exported.name, "package export names must be unique");
      const bool nativeIntegration = std::holds_alternative<NativeVixIntegration>(contract.integration);
      if (nativeIntegration != std::holds_alternative<NativeExportMapping>(exported.mapping))
        add(result, ValidationCode::invalid_export_mapping, exported.name, "export mapping does not match integration type");
      if (const auto *native = std::get_if<NativeExportMapping>(&exported.mapping); native && native->projectTarget.empty())
        add(result, ValidationCode::invalid_export_mapping, exported.name, "native export target must be nonempty");
      if (const auto *cmake = std::get_if<CMakeExportMapping>(&exported.mapping); cmake && cmake->cmakeTarget.empty())
        add(result, ValidationCode::invalid_export_mapping, exported.name, "CMake imported target must be nonempty");
    }
    if (const auto *cmake = std::get_if<CMakeConfigIntegration>(&contract.integration))
    {
      if (cmake->configName.empty()) add(result, ValidationCode::invalid_package_contract, "integration.config-name", "CMake config name must be nonempty");
    }
    return result;
  }

  ValidationResult validate_package_contract_paths(const PackageContract &contract,
                                                   const std::filesystem::path &packageRoot)
  {
    ValidationResult result;
    const auto *native = std::get_if<NativeVixIntegration>(&contract.integration);
    if (!native) return result;
    std::error_code ec;
    const auto root = std::filesystem::canonical(packageRoot, ec);
    if (ec || !std::filesystem::is_directory(root))
    {
      add(result, ValidationCode::invalid_include_root, packageRoot.string(), "package root must exist and be a directory");
      return result;
    }
    std::vector<std::string> normalizedRoots;
    for (const auto &raw : native->includeRoots)
    {
      const auto normalized = normalize_project_relative_path(raw);
      if (normalized.empty() || normalized != raw)
      {
        add(result, ValidationCode::invalid_include_root, raw, "include root must be a normalized package-relative path");
        continue;
      }
      if (normalized == "lib" || normalized.starts_with("lib/") || normalized == "bin" || normalized.starts_with("bin/"))
        add(result, ValidationCode::invalid_include_root, raw, "include root collides with Vix-managed install locations");
      if (std::find(normalizedRoots.begin(), normalizedRoots.end(), normalized) != normalizedRoots.end())
        add(result, ValidationCode::invalid_include_root, raw, "duplicate include root");
      for (const auto &prior : normalizedRoots)
        if (path_overlaps(prior, normalized)) add(result, ValidationCode::invalid_include_root, raw, "include roots must not overlap");
      normalizedRoots.push_back(normalized);
      const auto path = root / std::filesystem::path(normalized);
      bool hasSymlink = false;
      auto componentPath = root;
      for (const auto &component : std::filesystem::path(normalized))
      {
        componentPath /= component;
        const auto status = std::filesystem::symlink_status(componentPath, ec);
        if (ec) break;
        if (std::filesystem::is_symlink(status)) { hasSymlink = true; break; }
      }
      if (hasSymlink)
      {
        ec.clear();
        add(result, ValidationCode::invalid_include_root, raw, "publication root cannot traverse a symlink");
        continue;
      }
      if (ec)
      {
        ec.clear();
        add(result, ValidationCode::invalid_include_root, raw, "include root path cannot be inspected safely");
        continue;
      }
      ec.clear();
      const auto resolved = std::filesystem::canonical(path, ec);
      if (ec || !std::filesystem::is_directory(resolved))
      {
        ec.clear();
        add(result, ValidationCode::invalid_include_root, raw, "include root must exist and be a directory");
        continue;
      }
      const auto relative = resolved.lexically_relative(root);
      if (relative.empty() || relative.is_absolute() || *relative.begin() == "..")
        add(result, ValidationCode::invalid_include_root, raw, "include root resolves outside package root");
      std::filesystem::recursive_directory_iterator it(path, std::filesystem::directory_options::none, ec), end;
      for (; !ec && it != end; it.increment(ec))
        if (it->is_symlink(ec)) add(result, ValidationCode::invalid_include_root, raw, "symlinks are forbidden within publication roots");
      if (ec)
      {
        add(result, ValidationCode::invalid_include_root, raw, "publication root cannot be inspected safely");
        ec.clear();
      }
    }
    return result;
  }

  static ValidationResult validate_native_export_mappings_impl(const NativeProject &project,
                                                   const PackageContract &contract)
  {
    ValidationResult result;
    if (!std::holds_alternative<NativeVixIntegration>(contract.integration))
    {
      add(result, ValidationCode::invalid_package_contract, "integration",
        "native package validation requires native-vix integration");
      return result;
    }
    std::unordered_map<std::string, const NativeTarget *> targets;
    for (const auto &target : project.targets) targets.emplace(target.name, &target);
    for (const auto &item : contract.exports)
    {
      const auto *mapping = std::get_if<NativeExportMapping>(&item.mapping);
      if (!mapping) continue;
      const auto found = targets.find(mapping->projectTarget);
      if (found == targets.end())
        add(result, ValidationCode::invalid_export_mapping, item.name,
          "export '" + item.name + "' references unknown native project target: " +
            mapping->projectTarget);
      else if (found->second->kind != TargetKind::static_library &&
               found->second->kind != TargetKind::shared_library &&
               found->second->kind != TargetKind::interface_library)
        add(result, ValidationCode::invalid_export_mapping, item.name,
          "export '" + item.name + "' targets '" + mapping->projectTarget +
            "'; only static, shared, and interface targets may be exported");
    }
    return result;
  }

  static ValidationResult validate_native_package_impl(const NativeProject &project,
                                           const PackageContract &contract,
                                           const std::filesystem::path &packageRoot)
  {
    auto result = validate_native_project(project);
    const auto contractResult = validate_package_contract(contract);
    result.issues.insert(result.issues.end(), contractResult.issues.begin(), contractResult.issues.end());
    auto pathResult = validate_package_contract_paths(contract, packageRoot);
    result.issues.insert(result.issues.end(), pathResult.issues.begin(), pathResult.issues.end());
    const auto *integration = std::get_if<NativeVixIntegration>(&contract.integration);
    if (!integration)
    {
      add(result, ValidationCode::invalid_package_contract, "integration", "native package validation requires native-vix integration");
      return result;
    }
    if (!project.members.empty())
      add(result, ValidationCode::invalid_workspace_member, "workspace.members",
          "native-vix package workspace members require a workspace-aware dependency provider; composition is not supported yet");
    for (const auto &target : project.targets)
      if (!target.localUses.empty())
        add(result, ValidationCode::invalid_local_use, target.name + ".local-uses",
            "native-vix package local target uses require a workspace-aware dependency provider; composition is not supported yet");
    auto exportResult = validate_native_export_mappings_impl(project, contract);
    result.issues.insert(result.issues.end(), exportResult.issues.begin(), exportResult.issues.end());
    std::unordered_map<std::string, const NativeTarget *> targets;
    for (const auto &target : project.targets) targets.emplace(target.name, &target);
    std::unordered_set<std::string> exports;
    for (const auto &item : contract.exports)
    {
      const auto *mapping = std::get_if<NativeExportMapping>(&item.mapping);
      if (!mapping) continue;
      exports.insert(mapping->projectTarget);
    }
    std::unordered_set<std::string> closure;
    std::vector<std::string> pending(exports.begin(), exports.end());
    while (!pending.empty())
    {
      auto name = std::move(pending.back()); pending.pop_back();
      if (!closure.insert(name).second) continue;
      const auto found = targets.find(name);
      if (found == targets.end()) continue;
      for (const auto &use : found->second->uses) pending.push_back(use.target);
    }
    std::unordered_set<std::string> requirements;
    for (const auto &package : contract.packages) requirements.insert(package.alias);
    for (const auto &name : closure)
    {
      const auto found = targets.find(name);
      if (found == targets.end()) continue;
      for (const auto &use : found->second->packageUses)
        if (!requirements.contains(use.requirementAlias))
          add(result, ValidationCode::unknown_package_alias, name, "export closure uses undeclared package alias: " + use.requirementAlias);
      for (const auto &group : found->second->includes)
      {
        if (group.visibility == UsageVisibility::private_) continue;
        for (const auto &path : group.paths)
        {
          const auto normalized = normalize_project_relative_path(path);
          const auto matches = std::count_if(integration->includeRoots.begin(), integration->includeRoots.end(), [&](const auto &root)
          {
            const auto normalizedRoot = normalize_project_relative_path(root);
            return !normalized.empty() && !normalizedRoot.empty() && path_is_inside(normalized, normalizedRoot);
          });
          if (matches != 1) add(result, ValidationCode::invalid_include_root, name, "public/interface include must map through exactly one package include root: " + path);
        }
      }
    }
    return result;
  }

  ValidationResult validate_native_export_mappings(const NativeProject &project, const PackageContract &contract)
  {
    if (!vix::engine::native::has_native_feature_configuration(project))
      return validate_native_export_mappings_impl(project, contract);
    auto configured = vix::engine::native::configure_native_features(project);
    if (!configured.valid()) return adapt_native_validation(configured.validation);
    return validate_native_export_mappings_impl(NativeProject{std::move(*configured.project)}, contract);
  }

  ValidationResult validate_native_package(const NativeProject &project, const PackageContract &contract,
                                           const std::filesystem::path &packageRoot)
  {
    if (!vix::engine::native::has_native_feature_configuration(project))
      return validate_native_package_impl(project, contract, packageRoot);
    const auto declarations = validate_native_project(project);
    if (!declarations.valid()) return declarations;
    auto configured = vix::engine::native::configure_native_features(project);
    if (!configured.valid()) return adapt_native_validation(configured.validation);
    return validate_native_package_impl(NativeProject{std::move(*configured.project)}, contract, packageRoot);
  }

  ValidationResult validate_lockfile(const Lockfile &lockfile)
  {
    ValidationResult result;
    if (lockfile.format != 1) add(result, ValidationCode::unsupported_format, "format", "lockfile format must be 1");
    if (lockfile.roots.empty()) add(result, ValidationCode::noncanonical_empty_lock, "roots", "format-1 lockfiles are not persisted for empty root requirements");
    if (!valid_structural_digest(lockfile.rootRequirementsDigest)) add(result, ValidationCode::malformed_digest, "root-requirements-digest", "structural digest must be sha256 plus 64 lowercase hexadecimal digits");
    std::unordered_set<std::string> roots;
    for (const auto &root : lockfile.roots)
    {
      if (!valid_package_alias(root.alias) || !roots.insert(root.alias).second)
        add(result, ValidationCode::duplicate_lock_root, root.alias, "root aliases must be valid and unique");
      if (const auto *registry = std::get_if<NormalizedDeclaredRegistry>(&root.declared))
      {
        if (!valid_registry_id(registry->identity.registry) || !valid_registry_name(registry->identity.publisher) || !valid_registry_name(registry->identity.name))
          add(result, ValidationCode::invalid_package_identity, root.alias, "invalid registry root identity");
        validate_version_requirement(registry->requirement, result, root.alias);
      }
      else
      {
        const auto &git = std::get<NormalizedDeclaredGit>(root.declared);
        if (!valid_git_repository_identity(git.normalizedRepository) || !git.repositoryRoot)
          add(result, ValidationCode::invalid_package_identity, root.alias, "invalid Git root identity");
        std::visit([&](const auto &rev)
        {
          if (rev.value.empty()) add(result, ValidationCode::invalid_requirement, root.alias, "Git revision must be nonempty");
          using Revision = std::decay_t<decltype(rev)>;
          if constexpr (std::is_same_v<Revision, CommitRevision>)
            if (!valid_commit(rev.value)) add(result, ValidationCode::invalid_requirement, root.alias, "Git commit must be 40- or 64-character lowercase hexadecimal");
        }, git.revision);
      }
    }
    std::unordered_map<std::string, const LockNode *> nodes;
    std::vector<const LockNode *> uniqueNodes;
    auto idOf = [](const LockNode &node) -> const std::string &
    { return std::visit([](const auto &n) -> const std::string & { return n.id; }, node); };
    for (const auto &node : lockfile.nodes)
    {
      const auto &id = idOf(node);
      if (!valid_structural_digest(id)) add(result, ValidationCode::malformed_digest, id, "node ID must be sha256 plus 64 lowercase hexadecimal digits");
      if (id.empty() || !nodes.emplace(id, &node).second) add(result, ValidationCode::duplicate_lock_node, id, "lock node IDs must be nonempty and unique");
      else uniqueNodes.push_back(&node);
      std::visit([&](const auto &n)
      {
        using Node = std::decay_t<decltype(n)>;
        if (!valid_content_digest(n.contentDigest)) add(result, ValidationCode::malformed_digest, id, "content digest must be sha256 or sha512 with lowercase hexadecimal");
        if constexpr (std::is_same_v<Node, RegistryLockNode>)
        {
          if (!valid_registry_id(n.identity.registry) || !valid_registry_name(n.identity.publisher) || !valid_registry_name(n.identity.name) || !valid_version(n.version))
            add(result, ValidationCode::invalid_package_identity, id, "invalid registry lock node identity/version");
        }
        else
        {
          if (!valid_git_repository_identity(n.normalizedRepository) || !n.repositoryRoot ||
              !valid_commit(n.commit))
            add(result, ValidationCode::invalid_package_identity, id, "invalid Git lock node identity or commit");
        }
        std::unordered_set<std::string> aliases;
        for (const auto &edge : n.dependencies)
          if (!valid_package_alias(edge.alias) || !aliases.insert(edge.alias).second)
            add(result, ValidationCode::duplicate_dependency_alias, id, "dependency aliases must be valid and unique within a node");
      }, node);
    }
    for (std::size_t i = 0; i < uniqueNodes.size(); ++i)
      for (std::size_t j = i + 1; j < uniqueNodes.size(); ++j)
      {
        const bool sameIdentity = std::visit([&](const auto &left) -> bool
        {
          using Left = std::decay_t<decltype(left)>;
          const auto *right = std::get_if<Left>(uniqueNodes[j]);
          if (!right) return false;
          if constexpr (std::is_same_v<Left, RegistryLockNode>) return left.identity == right->identity;
          else return left.normalizedRepository == right->normalizedRepository && left.repositoryRoot == right->repositoryRoot;
        }, *uniqueNodes[i]);
        if (sameIdentity) add(result, ValidationCode::duplicate_lock_node, idOf(*uniqueNodes[j]), "one canonical package identity may have only one lock node");
      }
    for (const auto &root : lockfile.roots)
    {
      const auto found = nodes.find(root.node);
      if (found == nodes.end()) add(result, ValidationCode::unknown_lock_node, root.alias, "root references unknown lock node: " + root.node);
      else
      {
        const bool identityMatches = std::visit([&](const auto &declared) -> bool
        {
          using Declared = std::decay_t<decltype(declared)>;
          if constexpr (std::is_same_v<Declared, NormalizedDeclaredRegistry>)
          {
            const auto *node = std::get_if<RegistryLockNode>(found->second);
            return node && node->identity == declared.identity;
          }
          else
          {
            const auto *node = std::get_if<GitLockNode>(found->second);
            return node && node->normalizedRepository == declared.normalizedRepository && node->repositoryRoot == declared.repositoryRoot;
          }
        }, root.declared);
        if (!identityMatches) add(result, ValidationCode::invalid_package_identity, root.alias, "root declaration identity does not match its resolved lock node");
        if (identityMatches)
        {
          if (const auto *registry_declared = std::get_if<NormalizedDeclaredRegistry>(&root.declared))
          {
            const auto *node = std::get_if<RegistryLockNode>(found->second);
            if (node && !version_satisfies(node->version, registry_declared->requirement))
              add(result, ValidationCode::invalid_requirement, root.alias, "resolved registry version does not satisfy the declared requirement");
          }
          else if (const auto *git_declared = std::get_if<NormalizedDeclaredGit>(&root.declared))
          {
            if (const auto *node = std::get_if<GitLockNode>(found->second))
              if (const auto *commit = std::get_if<CommitRevision>(&git_declared->revision); commit && node->commit != commit->value)
                add(result, ValidationCode::invalid_requirement, root.alias, "resolved Git commit differs from the declared commit");
          }
        }
      }
    }
    for (const auto &node : lockfile.nodes)
      std::visit([&](const auto &n)
      {
        for (const auto &edge : n.dependencies)
          if (!nodes.contains(edge.node)) add(result, ValidationCode::unknown_lock_node, n.id, "dependency references unknown lock node: " + edge.node);
      }, node);

    std::unordered_map<std::string, int> state;
    std::vector<std::string> stack;
    std::function<void(const std::string &)> visit = [&](const std::string &id)
    {
      state[id] = 1; stack.push_back(id);
      const auto found = nodes.find(id);
      if (found != nodes.end()) std::visit([&](const auto &n)
      {
        for (const auto &edge : n.dependencies)
        {
          if (!nodes.contains(edge.node)) continue;
          if (state[edge.node] == 0) visit(edge.node);
          else if (state[edge.node] == 1)
          {
            auto begin = std::find(stack.begin(), stack.end(), edge.node);
            std::string cycle;
            for (auto it = begin; it != stack.end(); ++it) { if (!cycle.empty()) cycle += " -> "; cycle += *it; }
            cycle += " -> " + edge.node;
            add(result, ValidationCode::lock_cycle, id, "lock dependency cycle: " + cycle);
          }
        }
      }, *found->second);
      stack.pop_back(); state[id] = 2;
    };
    for (const auto &[id, _] : nodes) state[id] = 0;
    for (const auto &[id, _] : nodes) if (state[id] == 0) visit(id);
    return result;
  }
} // namespace vix::cli::project::native
