#ifndef VIX_CLI_NATIVE_PACKAGE_BUILD_STORAGE_HPP
#define VIX_CLI_NATIVE_PACKAGE_BUILD_STORAGE_HPP
#include <map>
#include <set>
#include <string_view>
#include <type_traits>
#include <vix/cli/project/native/Models.hpp>
#include <vix/engine/ArtifactCache.hpp>
#include <vix/engine/ContentHash.hpp>
namespace vix::cli::project::native::detail
{
  struct NativePackageBuildStorage
  {
    std::filesystem::path sourceMaterializations;
    std::map<std::string, std::filesystem::path> states;
    std::string diagnostic;
    [[nodiscard]] bool valid() const noexcept { return diagnostic.empty(); }
  };
  // Placement policy for an already validated and authenticated locked graph.
  // Source bytes are still admitted/materialized through the canonical store;
  // these paths never act as proof that a compiled artifact is valid.
  inline NativePackageBuildStorage native_package_build_storage(
      const Lockfile &lock,
      const vix::engine::ArtifactCachePaths &paths = vix::engine::ArtifactCachePaths::system_default())
  {
    NativePackageBuildStorage result;
    result.sourceMaterializations = paths.buildCacheRoot / "sources";
    std::map<std::string, const LockNode *> nodes;
    for (const auto &node : lock.nodes)
    {
      const bool inserted = std::visit([&](const auto &value) { return nodes.emplace(value.id, &node).second; }, node);
      if (!inserted)
      {
        result.diagnostic = "duplicate locked package owner for shared build storage";
        return result;
      }
    }
    const auto append = [](std::string &material, std::string_view value)
    {
      material += std::to_string(value.size());
      material += ':';
      material += value;
    };
    for (const auto &[id, node] : nodes)
    {
      std::vector<std::string> pending{id};
      std::set<std::string> closure;
      while (!pending.empty())
      {
        auto current = std::move(pending.back());
        pending.pop_back();
        if (!closure.insert(current).second)
          continue;
        const auto found = nodes.find(current);
        if (found == nodes.end())
        {
          result.diagnostic = "locked package dependency is missing from shared build storage";
          return result;
        }
        std::visit(
            [&](const auto &value)
            {
              for (const auto &edge : value.dependencies)
                pending.push_back(edge.node);
            },
            *found->second);
      }
      std::string material{"native-package-source-closure-v1\n"};
      for (const auto &identity : closure)
        std::visit(
            [&](const auto &value)
            {
              append(material, value.id);
              append(material, value.contentDigest);
              for (const auto &edge : value.dependencies)
              {
                append(material, edge.alias);
                append(material, edge.node);
              }
            },
            *nodes.at(identity));
      vix::engine::Artifact artifact;
      artifact.target = "native";
      artifact.compiler = "resolved";
      artifact.buildType = "contexts";
      artifact.fingerprint = vix::engine::sha256_hex(material);
      std::visit(
          [&](const auto &value)
          {
            using Node = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<Node, RegistryLockNode>)
            {
              artifact.package = value.identity.registry + "/" + value.identity.publisher + "/" + value.identity.name;
              artifact.version = std::to_string(value.version.major) + "." + std::to_string(value.version.minor) + "." +
                                 std::to_string(value.version.patch);
              if (value.version.prerelease)
                artifact.version += "-" + *value.version.prerelease;
            }
            else
            {
              artifact.package = value.normalizedRepository;
              artifact.version = value.commit;
            }
          },
          *node);
      result.states.emplace(id, vix::engine::ArtifactCache::artifact_path(paths, artifact));
    }
    return result;
  }
} // namespace vix::cli::project::native::detail
#endif
