#include <vix/engine/ContentHash.hpp>
#include <vix/cli/project/native/CanonicalHash.hpp>
#include "PackageVerificationMetrics.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace vix::cli::project::native
{
  namespace
  {
    void append_field(std::string &output, std::string_view name, std::string_view value)
    {
      output.append(name);
      output.push_back('=');
      output += std::to_string(value.size());
      output.push_back(':');
      if (!value.empty()) output.append(value.data(), value.size());
      output.push_back('\n');
    }

    std::string version_text(const Version &version)
    {
      std::string result = std::to_string(version.major) + "." +
        std::to_string(version.minor) + "." + std::to_string(version.patch);
      if (version.prerelease)
      {
        result.push_back('-');
        result += *version.prerelease;
      }
      return result;
    }

    template <typename Revision>
    std::pair<std::string_view, std::string_view> revision_mode(const Revision &revision)
    {
      return std::visit([](const auto &value) -> std::pair<std::string_view, std::string_view>
      {
        using Type = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Type, CommitRevision>) return {"commit", value.value};
        else if constexpr (std::is_same_v<Type, TagRevision>) return {"tag", value.value};
        else return {"branch", value.value};
      }, revision);
    }

    bool ascii_alias_less(std::string_view left, std::string_view right) noexcept
    {
      const auto common = std::min(left.size(), right.size());
      for (std::size_t i = 0; i < common; ++i)
      {
        const auto lhs = static_cast<unsigned char>(left[i]);
        const auto rhs = static_cast<unsigned char>(right[i]);
        if (lhs != rhs) return lhs < rhs;
      }
      return left.size() < right.size();
    }

    void append_root_entry(std::string &output, const RootRequirementDigestEntry &entry)
    {
      output += "entry\n";
      append_field(output, "alias", entry.alias);
      std::visit([&](const auto &declared)
      {
        using Type = std::decay_t<decltype(declared)>;
        if constexpr (std::is_same_v<Type, NormalizedDeclaredRegistry>)
        {
          append_field(output, "source", "registry");
          append_field(output, "registry", declared.identity.registry);
          append_field(output, "publisher", declared.identity.publisher);
          append_field(output, "name", declared.identity.name);
          std::visit([&](const auto &requirement)
          {
            using Mode = std::decay_t<decltype(requirement)>;
            if constexpr (std::is_same_v<Mode, ExactVersion>)
              append_field(output, "mode", "exact");
            else
              append_field(output, "mode", "compatible");
            append_field(output, "version", version_text(requirement.version));
          }, declared.requirement);
        }
        else
        {
          append_field(output, "source", "git");
          append_field(output, "repository", declared.normalizedRepository);
          append_field(output, "package-root", ".");
          const auto [mode, revision] = revision_mode(declared.revision);
          append_field(output, "mode", mode);
          append_field(output, "revision", revision);
        }
      }, entry.declared);
    }
  } // namespace

  std::string canonical_registry_node_bytes(const RegistryNodeIdentity &identity)
  {
    std::string output{"VIX-LOCK-NODE-v1\n"};
    append_field(output, "source", "registry");
    append_field(output, "registry", identity.package.registry);
    append_field(output, "publisher", identity.package.publisher);
    append_field(output, "name", identity.package.name);
    append_field(output, "version", version_text(identity.version));
    return output;
  }

  std::string canonical_git_node_bytes(const GitNodeIdentity &identity)
  {
    std::string output{"VIX-LOCK-NODE-v1\n"};
    append_field(output, "source", "git");
    append_field(output, "repository", identity.normalizedRepository);
    append_field(output, "package-root", ".");
    append_field(output, "commit", identity.commit);
    return output;
  }

  std::string sha256_hex(std::string_view bytes)
  {
    VIX_P10P_COUNT(digestComputations);
    VIX_P10P_TIMER(hashNs);
    return vix::engine::sha256_hex(bytes);
  }

  std::string sha256_digest(std::string_view bytes)
  { return "sha256:" + sha256_hex(bytes); }

  std::string registry_node_id(const RegistryNodeIdentity &identity)
  {
    VIX_P10P_COUNT(nodeIdentityDigests);
    return sha256_digest(canonical_registry_node_bytes(identity));
  }

  std::string git_node_id(const GitNodeIdentity &identity)
  {
    VIX_P10P_COUNT(nodeIdentityDigests);
    return sha256_digest(canonical_git_node_bytes(identity));
  }

  std::string canonical_root_requirements_bytes(const std::vector<RootRequirementDigestEntry> &requirements)
  {
    std::vector<const RootRequirementDigestEntry *> ordered;
    ordered.reserve(requirements.size());
    for (const auto &requirement : requirements) ordered.push_back(&requirement);
    std::sort(ordered.begin(), ordered.end(), [](const auto *left, const auto *right)
    { return ascii_alias_less(left->alias, right->alias); });

    std::string output{"VIX-ROOT-REQUIREMENTS-v1\n"};
    output += "count=" + std::to_string(ordered.size()) + "\n";
    for (const auto *entry : ordered) append_root_entry(output, *entry);
    return output;
  }

  std::string root_requirements_digest(const std::vector<RootRequirementDigestEntry> &requirements)
  {
    VIX_P10P_COUNT(rootRequirementDigests);
    return sha256_digest(canonical_root_requirements_bytes(requirements));
  }
} // namespace vix::cli::project::native
