#include <vix/cli/project/native/PackageBuildGraph.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/cli/build/CompilationPolicy.hpp>

#include <algorithm>
#include <cctype>
#include <exception>
#include <map>
#include <set>
#include <sstream>
#include <string_view>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <variant>

#include <vix/cli/project/native/Lockfile.hpp>
#include <vix/cli/project/native/CanonicalHash.hpp>
#include <vix/cli/project/native/ProjectLockState.hpp>
#include <vix/cli/project/native/SdkComponentContract.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/project/native/Validation.hpp>

namespace vix::cli::project::native
{
  namespace
  {
    using NodeMap = std::map<std::string, const LockNode *>;
    using RootMap = std::map<std::string, std::string>;
    using MaterializedMap = std::map<std::string, std::filesystem::path>;
    bool safe_cmake_name(std::string_view value)
    {
      if (value.empty() || value.front() == '-') return false;
      return std::all_of(value.begin(), value.end(), [](unsigned char c)
      { return std::isalnum(c) || c == '_' || c == '.' || c == '+' || c == ':' || c == '-'; });
    }

    bool safe_target_name(std::string_view value)
    {
      return !value.empty() && value.front() != '-' && std::all_of(value.begin(), value.end(),
        [](unsigned char c) { return std::isalnum(c) || c == '_' || c == '.' || c == '+' || c == '-'; });
    }

    std::string bracket(std::string_view value)
    {
      std::string equals;
      while (value.find("]" + equals + "]") != std::string_view::npos) equals.push_back('=');
      return "[" + equals + "[" + std::string{value} + "]" + equals + "]";
    }

    std::string literal_test_argument(std::string_view value)
    {
      // Delay literal '$' until generation, so user arguments cannot become
      // CMake generator expressions. The empty prefix also preserves a leading
      // newline, which CMake would otherwise discard in a bracket argument.
      std::string literal{"$<1:>"};
      for (const char ch : value)
        if (ch == '$') literal += "$<1:$>";
        else literal.push_back(ch);
      return bracket(literal);
    }

    std::string script_test_argument(std::string_view value)
    {
      // file(GENERATE) evaluates its content once; the resulting script is
      // parsed later. Quote both layers, preserving literal argv and variables.
      std::string result{"\""};
      for (const char ch : value)
        switch (ch)
        {
        case '\\': result += "\\\\"; break;
        case '"': result += "\\\""; break;
        case '$': result += "\\$<1:$>"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default: result.push_back(ch); break;
        }
      result.push_back('"');
      return result;
    }

    std::string test_seconds(std::chrono::milliseconds timeout)
    {
      const auto milliseconds = static_cast<std::int64_t>(timeout.count());
      return std::to_string(milliseconds / 1000) + "." +
          std::to_string(1000 + milliseconds % 1000).substr(1);
    }

    void issue(PackageBuildGraphResult &result, PackageBuildGraphIssueCode code,
      std::string subject, std::string message)
    { result.issues.push_back({code, std::move(subject), std::move(message)}); }

    const LockNode *find_node(const NodeMap &nodes, const std::string &id)
    {
      const auto found = nodes.find(id);
      return found == nodes.end() ? nullptr : found->second;
    }

    std::string kind_name(TargetKind kind)
    {
      switch (kind)
      {
        case TargetKind::executable: return "EXECUTABLE";
        case TargetKind::static_library: return "STATIC";
        case TargetKind::shared_library: return "SHARED";
        case TargetKind::interface_library: return "INTERFACE";
      }
      return {};
    }

    std::string visibility_name(UsageVisibility visibility)
    {
      switch (visibility)
      {
        case UsageVisibility::private_: return "PRIVATE";
        case UsageVisibility::public_: return "PUBLIC";
        case UsageVisibility::interface_: return "INTERFACE";
      }
      return {};
    }

    std::string standard_name(CxxStandard standard)
    { return standard == CxxStandard::cxx20 ? "20" : "23"; }

    std::string scoped_target(const std::string &node, const std::string &local)
    {
      return "vix_pkg_" + sha256_hex("VIX-PACKAGE-TARGET-v1\n" + node + "\n" + local);
    }

    struct PackageInfo
    {
      std::filesystem::path root;
      PackageContract contract;
      std::optional<NativeProject> project;
      std::map<std::string, std::string> exports;
    };

    bool matches_contract_identity(const LockNode &node, const PackageContractIdentity &identity)
    {
      if (const auto *registry = std::get_if<RegistryLockNode>(&node))
      {
        const auto *declared = std::get_if<RegistryPackageContractIdentity>(&identity);
        return declared && declared->identity == registry->identity && declared->version == registry->version;
      }
      return std::holds_alternative<GitPackageContractIdentity>(identity);
    }

    const std::vector<LockDependency> &dependencies(const LockNode &node)
    { return std::visit([](const auto &value) -> const auto & { return value.dependencies; }, node); }

    bool requirement_matches_node(const PackageRequirement &requirement, const LockNode &child)
    {
      if (const auto *registryRequirement = std::get_if<RegistryRequirement>(&requirement.source))
      {
        const auto *registry = std::get_if<RegistryLockNode>(&child);
        if (!registry || registry->identity != registryRequirement->identity) return false;
        return std::visit([&](const auto &versionRequirement)
        {
          using Requirement = std::decay_t<decltype(versionRequirement)>;
          if constexpr (std::is_same_v<Requirement, ExactVersion>)
            return registry->version == versionRequirement.version;
          else
          {
            const auto &minimum = versionRequirement.version;
            if (registry->version.prerelease || minimum.prerelease || registry->version.major != minimum.major ||
                std::tie(registry->version.major, registry->version.minor, registry->version.patch) <
                  std::tie(minimum.major, minimum.minor, minimum.patch)) return false;
            if (minimum.major != 0) return true;
            if (minimum.minor != 0) return registry->version.minor == minimum.minor;
            return registry->version.minor == 0 && registry->version.patch == minimum.patch;
          }
        }, registryRequirement->version);
      }
      const auto &gitRequirement = std::get<GitRequirement>(requirement.source);
      const auto *git = std::get_if<GitLockNode>(&child);
      return git && git->repositoryRoot && gitRequirement.repositoryRoot &&
        git->normalizedRepository == gitRequirement.normalizedRepository;
    }

    bool validate_declared_dependencies(const std::vector<PackageRequirement> &declared,
      const LockNode &node, const NodeMap &nodes)
    {
      if (declared.size() != dependencies(node).size()) return false;
      std::map<std::string, std::string> aliases;
      for (const auto &dependency : dependencies(node)) aliases.emplace(dependency.alias, dependency.node);
      for (const auto &requirement : declared)
      {
        const auto edge = aliases.find(requirement.alias);
        if (edge == aliases.end()) return false;
        const auto *child = find_node(nodes, edge->second);
        if (!child || !requirement_matches_node(requirement, *child)) return false;
      }
      return true;
    }

    void append_target(std::ostringstream &out, const NativeTarget &target,
      const std::filesystem::path &root, std::string_view generatedName,
      std::optional<CxxStandard> projectStandard, PackageBuildGraphResult &result,
      vix::engine::SanitizerMode diagnosticMode)
    {
      if (!safe_target_name(generatedName))
      {
        issue(result, PackageBuildGraphIssueCode::target_collision, std::string{generatedName},
          "target name cannot be represented safely in CMake");
        return;
      }
      out << (target.kind == TargetKind::executable ? "add_executable(" : "add_library(")
          << generatedName;
      if (target.kind != TargetKind::executable) out << " " << kind_name(target.kind);
      for (const auto &source : target.sources)
        out << "\n  " << bracket((root / std::filesystem::path{source}).lexically_normal().generic_string());
      out << ")\n";
      if (target.kind == TargetKind::executable ||
          target.kind == TargetKind::shared_library)
        out << "set_property(TARGET " << generatedName
            << " PROPERTY BUILD_RPATH_USE_ORIGIN TRUE)\n";

      const auto standard = target.cxxStandard.value_or(projectStandard.value_or(CxxStandard::cxx20));
      out << "target_compile_features(" << generatedName << " " << visibility_name(
          target.kind == TargetKind::executable ? UsageVisibility::private_ :
            (target.kind == TargetKind::interface_library ? UsageVisibility::interface_ : UsageVisibility::public_))
          << " cxx_std_" << standard_name(standard) << ")\n";

      if (target.kind != TargetKind::interface_library)
      {
        out << "if (MSVC)\n"
            << "  target_compile_options(" << generatedName << " PRIVATE";
        for (const auto option : vix::cli::build::msvc_default_warning_options)
          out << " " << option;
        out << ")\n"
            << "elseif (CMAKE_CXX_COMPILER_ID MATCHES \"^(GNU|Clang|AppleClang)$\")\n"
            << "  target_compile_options(" << generatedName << " PRIVATE";
        for (const auto option : vix::cli::build::gnu_default_warning_options)
          out << " " << option;
        out << ")\nendif()\n";
      }

      if (target.outputName)
        out << "set_target_properties(" << generatedName << " PROPERTIES OUTPUT_NAME " << bracket(*target.outputName) << ")\n";
      if (target.libraryPrefix)
        out << "set_target_properties(" << generatedName << " PROPERTIES PREFIX " << bracket(*target.libraryPrefix) << ")\n";
      if (target.sharedVersion)
        out << "set_target_properties(" << generatedName << " PROPERTIES VERSION " << bracket(target.sharedVersion->version)
            << " SOVERSION " << bracket(target.sharedVersion->abi) << ")\n";

      for (const auto &group : target.includes)
        for (const auto &path : group.paths)
          out << "target_include_directories(" << generatedName << " " << visibility_name(group.visibility)
              << " " << bracket((root / std::filesystem::path{path}).lexically_normal().generic_string()) << ")\n";
      for (const auto &group : target.definitions)
        for (const auto &value : group.values)
          out << "target_compile_definitions(" << generatedName << " " << visibility_name(group.visibility)
              << " " << bracket(value) << ")\n";
      for (const auto &requirement : target.systemRequirements)
        if (requirement.kind == SystemRequirementKind::threads)
          out << "target_link_libraries(" << generatedName << " " << visibility_name(requirement.visibility)
              << " Threads::Threads)\n";
        else if (requirement.kind == SystemRequirementKind::math)
          out << "if (UNIX)\n  target_link_libraries(" << generatedName << " " << visibility_name(requirement.visibility)
              << " m)\nendif()\n";
        else if (requirement.kind == SystemRequirementKind::dynamic_loader)
          out << "if (NOT CMAKE_SYSTEM_NAME MATCHES \"^(Linux|Darwin|Android)$\")\n"
              << "  message(FATAL_ERROR \"A dynamic-loader system capability requires Linux, macOS or Android\")\nendif()\n"
              << "if (CMAKE_DL_LIBS)\n  target_link_libraries(" << generatedName << " " << visibility_name(requirement.visibility)
              << " ${CMAKE_DL_LIBS})\nendif()\n";
        else if (requirement.kind == SystemRequirementKind::apple_framework)
          out << "if (NOT APPLE)\n  message(FATAL_ERROR \"A framework system capability requires a macOS target\")\nendif()\n"
              << "target_link_libraries(" << generatedName << " " << visibility_name(requirement.visibility)
              << " " << bracket("-framework " + requirement.name) << ")\n";
        else
          out << "if (NOT WIN32)\n  message(FATAL_ERROR \"A Windows system capability requires a Windows target\")\nendif()\n"
              << "target_link_libraries(" << generatedName << " " << visibility_name(requirement.visibility)
              << " " << to_string(requirement.kind) << ")\n";

      if (diagnosticMode != vix::engine::SanitizerMode::None)
      {
        const char *scope = target.kind == TargetKind::interface_library ? "INTERFACE" : "PRIVATE";
        out << "if (NOT CMAKE_CXX_COMPILER_ID MATCHES \"^(GNU|Clang|AppleClang)$\")\n"
            << "  message(FATAL_ERROR \"Vix sanitizers require a qualified GCC or Clang compiler\")\n"
            << "endif()\n";
        const auto emit_options = [&](std::string_view profile)
        {
          const auto policy = vix::cli::build::resolve_gnu_compilation_policy(
            profile, diagnosticMode, vix::cli::build::DefaultWarningMode::Omitted);
          out << "target_compile_options(" << generatedName << " " << scope;
          for (const auto &option : policy.compileOptions)
            out << " " << option;
          out << ")\n";
          if (target.kind == TargetKind::executable || target.kind == TargetKind::shared_library)
          {
            out << "target_link_options(" << generatedName << " PRIVATE";
            for (const auto &option : policy.linkOptions)
              out << " " << option;
            out << ")\n";
          }
        };
        out << "if (CMAKE_BUILD_TYPE STREQUAL \"Release\")\n";
        emit_options("release");
        out << "else()\n";
        emit_options("debug");
        out << "endif()\n";
      }
    }
  }

  static PackageBuildGraphResult resolve_package_build_graph_impl(const NativeProject &project,
    const std::filesystem::path &projectRoot, const Lockfile &lockfile,
    const std::vector<MaterializedLockedPackage> &packages, RootImportAvailability imports,
    const vix::engine::native::NativeSourcePlatform *platform, ConditionalInputAvailability conditional)
  {
    PackageBuildGraphResult result;
    try
    {
    const auto projectValidation = validate_native_project(project);
    if (!projectValidation.valid())
    {
      for (const auto &constraint : projectValidation.issues)
        issue(result, PackageBuildGraphIssueCode::invalid_project, constraint.subject, constraint.message);
      return result;
    }
    if (!project.members.empty())
      issue(result, PackageBuildGraphIssueCode::invalid_project, "workspace.members",
          "workspace members require a workspace-aware dependency provider; this package graph resolver cannot compose workspaces");
    for (const auto &target : project.targets)
      if (!target.localUses.empty())
        issue(result, PackageBuildGraphIssueCode::invalid_project, target.name + ".local-uses",
            "local target uses require a workspace-aware dependency provider; this package graph resolver cannot resolve them");
    if (!result.issues.empty()) return result;
    const auto root = std::filesystem::absolute(projectRoot).lexically_normal();
    const auto projectPaths = imports == RootImportAvailability::deferred_to_native_plan
        ? validate_native_build_paths(project, root, platform, conditional) : validate_native_project_paths(project, root, true, platform, conditional);
    if (!projectPaths.valid())
    {
      const auto &constraint = projectPaths.issues.front();
      issue(result, PackageBuildGraphIssueCode::invalid_project, constraint.subject,
        "native project " + constraint.subject + ": " + constraint.message);
      return result;
    }
    const bool hasPackageRequirements = !project.packages.empty();
    const bool hasValidPackageGraph = hasPackageRequirements
      ? validate_lockfile(lockfile).valid() && validate_lockfile_integrity(lockfile).valid()
      : lockfile.roots.empty() && lockfile.nodes.empty() && packages.empty() &&
          validate_lockfile_integrity(lockfile).valid();
    if (!hasValidPackageGraph)
    {
      issue(result, PackageBuildGraphIssueCode::invalid_lockfile, "vix.lock",
        "locked package graph is semantically invalid or fails integrity validation");
      return result;
    }
    if (project_requirements_digest(project) != lockfile.rootRequirementsDigest)
    {
      issue(result, PackageBuildGraphIssueCode::invalid_lockfile, "vix.lock",
        "lock root requirements do not match the current native project");
      return result;
    }

    NodeMap nodes;
    for (const auto &node : lockfile.nodes)
      std::visit([&](const auto &value) { nodes.emplace(value.id, &node); }, node);
    RootMap roots;
    std::set<std::string> reachable;
    std::vector<std::string> pending;
    for (const auto &lockRoot : lockfile.roots)
    {
      roots.emplace(lockRoot.alias, lockRoot.node);
      pending.push_back(lockRoot.node);
    }
    while (!pending.empty())
    {
      auto id = std::move(pending.back()); pending.pop_back();
      if (!reachable.insert(id).second) continue;
      const auto *node = find_node(nodes, id);
      if (!node) { issue(result, PackageBuildGraphIssueCode::invalid_lockfile, id, "locked dependency node is missing"); continue; }
      for (const auto &dependency : dependencies(*node)) pending.push_back(dependency.node);
    }

    MaterializedMap materialized;
    for (const auto &entry : packages)
    {
      if (!reachable.contains(entry.nodeId))
        issue(result, PackageBuildGraphIssueCode::unexpected_materialization, entry.nodeId,
          "materialized package is not reachable from the lock roots");
      const auto *node = find_node(nodes, entry.nodeId);
      if (!node || std::visit([&](const auto &value) { return value.contentDigest != entry.content.digest(); }, *node))
        issue(result, PackageBuildGraphIssueCode::invalid_lockfile, entry.nodeId,
          "materialized content identity does not match the lock node digest");
      if (!materialized.emplace(entry.nodeId, std::filesystem::absolute(entry.root).lexically_normal()).second)
        issue(result, PackageBuildGraphIssueCode::unexpected_materialization, entry.nodeId,
          "duplicate materialization supplied for one lock node");
    }
    for (const auto &id : reachable)
      if (!materialized.contains(id)) issue(result, PackageBuildGraphIssueCode::missing_materialization,
        id, "locked package has no P10R-A materialized root");
    if (!result.issues.empty()) return result;

    std::map<std::string, PackageInfo> info;
    std::set<std::string> cmakeTargets;
    std::map<std::string, std::string> cmakeTargetOwners;
    std::map<std::string, std::string> cmakeConfigOwners;
    std::set<std::string> generatedTargets;
    for (const auto &target : project.targets)
    {
      if (!safe_target_name(target.name) || !generatedTargets.insert(target.name).second)
        issue(result, PackageBuildGraphIssueCode::target_collision, target.name, "root target name is invalid or collides");
    }

    for (const auto &id : reachable)
    {
      const auto *node = find_node(nodes, id);
      const auto packageRoot = materialized.at(id);
      std::error_code rootError;
      if (!std::filesystem::is_directory(packageRoot, rootError) || rootError)
      {
        issue(result, PackageBuildGraphIssueCode::missing_materialization, id,
          "supplied materialized package root is missing or is not a directory");
        continue;
      }
      const auto contractPath = packageRoot / "vix.package.toml";
      const auto parsedContract = parse_package_contract_file(contractPath);
      if (!std::filesystem::exists(contractPath))
      {
        issue(result, PackageBuildGraphIssueCode::missing_package_metadata, id,
          "materialized package is missing vix.package.toml");
        continue;
      }
      if (!parsedContract.valid())
      {
        issue(result, PackageBuildGraphIssueCode::invalid_package_contract, id,
          "materialized vix.package.toml: " + parsedContract.issues.front().fieldPath +
            ": " + parsedContract.issues.front().message);
        continue;
      }
      const auto &contract = *parsedContract.value;
      const auto contractValidation = validate_package_contract(contract);
      if (!contractValidation.valid())
      {
        issue(result, PackageBuildGraphIssueCode::invalid_package_contract, id,
          "materialized vix.package.toml: " + contractValidation.issues.front().subject +
            ": " + contractValidation.issues.front().message);
        continue;
      }
      if (!matches_contract_identity(*node, contract.identity) ||
          !validate_declared_dependencies(contract.packages, *node, nodes))
      {
        issue(result, PackageBuildGraphIssueCode::invalid_package_contract, id,
          "package contract does not match the exact locked identity or dependency aliases");
        continue;
      }
      PackageInfo package{packageRoot, contract, std::nullopt, {}};
      if (const auto *nativeIntegration = std::get_if<NativeVixIntegration>(&contract.integration))
      {
        (void)nativeIntegration;
        const auto nativeManifestPath = packageRoot / "vix.toml";
        if (!std::filesystem::exists(nativeManifestPath))
        {
          issue(result, PackageBuildGraphIssueCode::missing_package_metadata, id,
            "native-vix package is missing vix.toml");
          continue;
        }
        auto parsedProject = parse_native_manifest_file(nativeManifestPath);
        if (!parsedProject.valid())
        {
          issue(result, PackageBuildGraphIssueCode::invalid_native_package, id,
            "materialized vix.toml: " + parsedProject.issues.front().fieldPath +
              ": " + parsedProject.issues.front().message);
          continue;
        }
        if (vix::engine::native::has_native_feature_configuration(*parsedProject.value))
        {
          const auto declarations = validate_native_project(*parsedProject.value);
          if (!declarations.valid())
          {
            issue(result, PackageBuildGraphIssueCode::invalid_native_package, id,
                "native declarations: " + declarations.issues.front().subject + ": " + declarations.issues.front().message);
            continue;
          }
          auto configured = vix::engine::native::configure_native_features(*parsedProject.value);
          if (!configured.valid())
          {
            issue(result, PackageBuildGraphIssueCode::invalid_native_package, id,
                "native feature configuration: " + configured.validation.issues.front().message);
            continue;
          }
          parsedProject.value = NativeProject{std::move(*configured.project)};
        }
        const auto pathValidation = validate_native_project_paths(*parsedProject.value, packageRoot, true, platform, conditional);
        if (!pathValidation.valid())
        {
          issue(result, PackageBuildGraphIssueCode::invalid_native_package, id,
            "materialized vix.toml: " + pathValidation.issues.front().subject +
              ": " + pathValidation.issues.front().message);
          continue;
        }
        const auto packageValidation = validate_native_package(*parsedProject.value, contract, packageRoot);
        if (!packageValidation.valid())
        {
          issue(result, PackageBuildGraphIssueCode::invalid_native_package, id,
            "native-vix package: " + packageValidation.issues.front().subject +
              ": " + packageValidation.issues.front().message);
          continue;
        }
        package.project = *parsedProject.value;
        for (const auto &target : package.project->targets)
        {
          if (!safe_target_name(target.name) ||
              !generatedTargets.insert(scoped_target(id, target.name)).second)
            issue(result, PackageBuildGraphIssueCode::target_collision, target.name,
              "package target name collides with another target in the locked build graph");
        }
        for (const auto &exported : contract.exports)
        {
          const auto *mapping = std::get_if<NativeExportMapping>(&exported.mapping);
          if (!mapping) { issue(result, PackageBuildGraphIssueCode::invalid_package_contract, id,
              "native-vix export has a non-native mapping"); continue; }
          if (!package.exports.emplace(exported.name, scoped_target(id, mapping->projectTarget))
                   .second)
            issue(result, PackageBuildGraphIssueCode::invalid_package_contract, exported.name, "duplicate export name");
        }
      }
      else
      {
        const auto &integration = std::get<CMakeConfigIntegration>(contract.integration);
        const auto [configOwner, configInserted] = cmakeConfigOwners.emplace(integration.configName, id);
        if (!configInserted && configOwner->second != id)
          issue(result, PackageBuildGraphIssueCode::target_collision, integration.configName,
            "distinct locked packages require the same CMake config name");
        for (const auto &exported : contract.exports)
        {
          const auto *mapping = std::get_if<CMakeExportMapping>(&exported.mapping);
          if (!mapping || !safe_cmake_name(mapping->cmakeTarget) || !safe_target_name(integration.configName))
          {
            issue(result, PackageBuildGraphIssueCode::invalid_package_contract, exported.name,
              "CMake-config export/config name is invalid");
            continue;
          }
          if (!package.exports.emplace(exported.name, mapping->cmakeTarget).second)
            issue(result, PackageBuildGraphIssueCode::invalid_package_contract, exported.name, "duplicate export name");
          const auto [owner, inserted] = cmakeTargetOwners.emplace(mapping->cmakeTarget, id);
          if (!inserted && owner->second != id)
            issue(result, PackageBuildGraphIssueCode::target_collision, mapping->cmakeTarget,
              "distinct locked packages declare the same public CMake target");
          cmakeTargets.insert(mapping->cmakeTarget);
        }
      }
      info.emplace(id, std::move(package));
    }
    for (const auto &name : cmakeTargets)
      if (generatedTargets.contains(name)) issue(result, PackageBuildGraphIssueCode::target_collision, name,
        "declared CMake package target collides with a generated Vix target");
    if (!result.issues.empty()) return result;

    for (const auto &[id, package] : info)
      if (const auto *integration = std::get_if<CMakeConfigIntegration>(&package.contract.integration))
      {
        PackageBuildGraphResult::CMakePackage resolved;
        resolved.nodeId = id;
        resolved.sourceRoot = package.root;
        resolved.configName = integration->configName;
        for (const auto &[name, target] : package.exports)
        {
          (void)name;
          resolved.exportedTargets.push_back(target);
        }
        result.cmakePackages.push_back(std::move(resolved));
      }

    auto package_target = [&](const std::string &nodeId, const std::string &alias, const std::string &exportName)
      -> std::optional<std::string>
    {
      const auto *node = find_node(nodes, nodeId);
      if (!node) return std::nullopt;
      const auto &packageDeps = dependencies(*node);
      const auto dependency = std::find_if(packageDeps.begin(), packageDeps.end(), [&](const auto &item)
        { return item.alias == alias; });
      if (dependency == packageDeps.end()) return std::nullopt;
      const auto package = info.find(dependency->node);
      if (package == info.end()) return std::nullopt;
      const auto exported = package->second.exports.find(exportName);
      return exported == package->second.exports.end() ? std::nullopt : std::optional<std::string>{exported->second};
    };

    auto append_uses = [&](const NativeProject &nativeProject, const std::string &nodeId,
      bool rootProject, const std::filesystem::path &packageRoot)
    {
      auto generation = std::make_shared<vix::engine::native::NativeGenerationCatalog>();
      generation->generators = nativeProject.generators;
      for (const auto &generator : nativeProject.generators)
        if (!generator.hostTarget.empty())
        {
          if (!generator.hostMember.empty() && generator.hostMember != ".")
          {
            issue(result, PackageBuildGraphIssueCode::invalid_native_package, generator.name,
                "workspace host tools require a resolved local workspace");
            return;
          }
          generation->hostTargets.emplace(generator.name, rootProject ? generator.hostTarget : scoped_target(nodeId, generator.hostTarget));
        }
      for (const auto &target : nativeProject.targets)
      {
        const auto from = rootProject ? target.name : scoped_target(nodeId, target.name);
        PackageBuildGraphResult::ResolvedTarget resolved;
        resolved.packageNodeId = nodeId;
        resolved.localName = target.name;
        resolved.buildName = from;
        resolved.sourceRoot = packageRoot;
        resolved.projectStandard = nativeProject.cxxStandard;
        resolved.projectFormat = nativeProject.format;
        resolved.projectCStandard = nativeProject.cStandard;
        resolved.target = target;
        if (!generation->generators.empty()) resolved.generation = generation;
        for (const auto &use : target.uses)
        {
          const auto to = rootProject ? use.target : scoped_target(nodeId, use.target);
          resolved.resolvedUses.push_back({use.visibility, to});
        }
        for (const auto &use : target.packageUses)
        {
          std::optional<std::string> to;
          if (rootProject)
          {
            const auto rootNode = roots.find(use.requirementAlias);
            if (rootNode != roots.end())
            {
              const auto package = info.find(rootNode->second);
              if (package != info.end())
              {
                const auto exported = package->second.exports.find(use.exportName);
                if (exported != package->second.exports.end()) to = exported->second;
              }
            }
          }
          else to = package_target(nodeId, use.requirementAlias, use.exportName);
          if (!to) issue(result, PackageBuildGraphIssueCode::missing_declared_target,
            from + ":" + use.requirementAlias + ":" + use.exportName,
            "locked package export referenced by target use is unavailable");
          else
          {
            resolved.resolvedUses.push_back({use.visibility, *to});
          }
        }
        for (const auto &reference : target.pathDefinitions)
          if (!reference.target.empty()) resolved.resolvedArtifactTargets.push_back(rootProject ? reference.target : scoped_target(nodeId, reference.target));
        for (const auto &use : target.artifactUses)
          resolved.resolvedArtifactTargets.push_back(rootProject ? use.target : scoped_target(nodeId, use.target));
        result.resolvedTargets.push_back(std::move(resolved));
      }
    };
    for (const auto &[id, package] : info)
      if (package.project) append_uses(*package.project, id, false, package.root);
    append_uses(project, {}, true, root);

    if (!project.tests.empty())
    {
      std::set<std::string> testNames;
      std::set<std::string> rootTargetNames;
      for (const auto &target : project.targets) rootTargetNames.insert(target.name);
      for (const auto &test : project.tests)
      {
        if (test.name.empty() || !testNames.insert(test.name).second ||
            (test.command.empty() && !rootTargetNames.contains(test.target)))
        {
          issue(result, PackageBuildGraphIssueCode::invalid_project, test.name,
            "test registration is duplicate or references an unavailable root target");
          continue;
        }
      }
    }

    return result;
    }
    catch (const std::exception &error)
    {
      issue(result, PackageBuildGraphIssueCode::filesystem_failure, "build graph",
        std::string{"filesystem or metadata inspection failed: "} + error.what());
      return result;
    }
  }

  PackageBuildGraphResult resolve_package_build_graph(const NativeProject &project,
    const std::filesystem::path &projectRoot, const Lockfile &lockfile,
    const std::vector<MaterializedLockedPackage> &packages, RootImportAvailability imports,
    const vix::engine::native::NativeSourcePlatform *platform, ConditionalInputAvailability conditional)
  {
    if (imports != RootImportAvailability::required && imports != RootImportAvailability::deferred_to_native_plan)
    {
      PackageBuildGraphResult result;
      issue(result, PackageBuildGraphIssueCode::invalid_project, project.name, "unknown root import availability policy");
      return result;
    }
    if (!vix::engine::native::has_native_feature_configuration(project))
      return resolve_package_build_graph_impl(project, projectRoot, lockfile, packages, imports, platform, conditional);
    const auto declarations = validate_native_project(project);
    if (!declarations.valid())
    {
      PackageBuildGraphResult result;
      issue(result, PackageBuildGraphIssueCode::invalid_project, project.name,
          "native declarations: " + declarations.issues.front().subject + ": " + declarations.issues.front().message);
      return result;
    }
    auto configured = vix::engine::native::configure_native_features(project);
    if (!configured.valid())
    {
      PackageBuildGraphResult result;
      issue(result, PackageBuildGraphIssueCode::invalid_project, project.name,
          "native feature configuration: " + configured.validation.issues.front().message);
      return result;
    }
    return resolve_package_build_graph_impl(NativeProject{std::move(*configured.project)}, projectRoot, lockfile, packages, imports, platform, conditional);
  }

  PackageBuildGraphResult resolve_package_build_graph(const NativeProject &project,
    const std::filesystem::path &projectRoot, const Lockfile &lockfile,
    const std::vector<MaterializedLockedPackage> &packages)
  { return resolve_package_build_graph(project, projectRoot, lockfile, packages, RootImportAvailability::required); }

  PackageBuildGraphResult generate_package_build_graph(const NativeProject &project,
    const std::filesystem::path &projectRoot, const Lockfile &lockfile,
    const std::vector<MaterializedLockedPackage> &packages,
    vix::engine::SanitizerMode diagnosticMode)
  {
    return generate_package_build_graph(project,
        resolve_package_build_graph(project, projectRoot, lockfile, packages),
        diagnosticMode);
  }

  static PackageBuildGraphResult generate_package_build_graph_impl(const NativeProject &project,
    PackageBuildGraphResult result, vix::engine::SanitizerMode diagnosticMode)
  {
    if (!result.valid()) return result;
    result.cmakeLists.reset();
    for (const auto &test : project.tests)
      if (!test.command.empty())
        issue(result, PackageBuildGraphIssueCode::invalid_project, test.name + ".command",
            "host test commands require the native Engine backend; the CMake compatibility bridge cannot preserve them");
    for (const auto &test : project.tests)
      if (!test.operatingSystems.empty() || !test.architectures.empty())
        issue(result, PackageBuildGraphIssueCode::invalid_project, test.name + ".when",
            "native execution-host test eligibility requires the native Engine backend");
    for (const auto &test : project.tests)
      if (test.skipExitCode && (test.expectedExitCode != 0 || !test.environment.empty()))
        issue(result, PackageBuildGraphIssueCode::invalid_project, test.name + ".skip-exit-code",
            "combined skip status, nonzero expectations or environment proxies require native Engine process observation");
    for (const auto &test : project.tests)
      if (!test.artifactArguments.empty())
        issue(result, PackageBuildGraphIssueCode::invalid_project, test.name + ".artifact-arguments",
            "test artifact arguments require the native Engine backend; the CMake compatibility bridge cannot preserve them");
    for (const auto &test : project.tests)
      if (test.kind != NativeTestKind::run)
        issue(result, PackageBuildGraphIssueCode::invalid_project, test.name + ".kind",
            (test.kind == NativeTestKind::compile_pass ? "compile-pass" : "compile-fail") +
            std::string{" requires native Engine compiler-evidence checks; the CMake compatibility bridge cannot preserve them"});
    for (const auto &entry : result.resolvedTargets)
    {
      const auto unsupported = [&]() -> std::string_view {
        const auto &target = entry.target;
        if (!target.pathDefinitions.empty()) return "path-valued compilation definitions";
        if (!target.artifactUses.empty()) return "artifact availability dependencies";
        if (target.hostTool || !target.generatedSources.empty() || !target.generatedIncludes.empty() ||
            !target.generatorUses.empty() || (entry.generation && !entry.generation->generators.empty())) return "native generators and host tools";
        if (!target.sourceGroups.empty()) return "platform source groups";
        if (!target.platformRequirements.empty()) return "platform usage requirements";
        if (!target.configuredHeaders.empty()) return "configured headers";
        if (!target.configuredSources.empty()) return "configured sources";
        if (target.interproceduralOptimization || !target.interproceduralOptimizationProfiles.empty()) return "interprocedural optimization";
        if (!target.compileRequirements.empty()) return "typed compilation requirements";
        if (target.language) return "explicit compilation language";
        if (target.cStandard || entry.projectCStandard) return "C standard requirements";
        if (std::any_of(target.sources.begin(), target.sources.end(), [](const auto &source) {
              return std::filesystem::path{source}.extension() == ".c";
            })) return "C sources";
        if (!target.defaultBuild) return "default-build selection";
        if (!target.requiresFeatures.empty() || !target.featureUses.empty()) return "unresolved feature selection";
        return {};
      }();
      if (!unsupported.empty())
        issue(result, PackageBuildGraphIssueCode::invalid_project, entry.buildName,
            "CMake compatibility projection cannot preserve " + std::string{unsupported} + "; use the native Engine backend");
      if (!entry.target.localUses.empty())
        issue(result, PackageBuildGraphIssueCode::invalid_project, entry.buildName,
            "resolved native target retains unresolved local target uses; resolve workspace edges before projecting the graph");
      if (vix::engine::native::native_target_is_imported(entry.target))
      {
        // The CMake bridge does not yet own content-based publication receipts
        // for prebuilt native inputs. Never silently discard their declaration.
        issue(result, PackageBuildGraphIssueCode::invalid_project, entry.buildName,
            "prebuilt native libraries require the native Engine backend; the CMake bridge is not qualified for imported inputs");
      }
    }
    if (!result.valid()) return result;

    std::ostringstream out;
    out << "cmake_minimum_required(VERSION 3.20)\nproject(" << bracket(project.name)
        << " LANGUAGES CXX)\nset(CMAKE_EXPORT_COMPILE_COMMANDS ON)\n";
    if (std::any_of(result.resolvedTargets.begin(), result.resolvedTargets.end(), [](const auto &entry) {
        return std::any_of(entry.target.systemRequirements.begin(), entry.target.systemRequirements.end(),
            [](const auto &requirement) { return requirement.kind == SystemRequirementKind::threads; });
      }))
      out << "set(THREADS_PREFER_PTHREAD_FLAG TRUE)\nfind_package(Threads REQUIRED)\n";
    if (diagnosticMode != vix::engine::SanitizerMode::None)
      out << "if(NOT CMAKE_CXX_COMPILER_ID MATCHES \"GNU|Clang|AppleClang\")\n"
          << "  message(FATAL_ERROR \"Vix diagnostic modes require GCC or Clang\")\n"
          << "endif()\n";

    std::map<std::string, std::filesystem::path> configs;
    for (const auto &package : result.cmakePackages)
    {
      out << "list(PREPEND CMAKE_PREFIX_PATH "
          << bracket(package.sourceRoot.generic_string()) << ")\n";
      configs.emplace(package.configName, package.sourceRoot);
    }
    for (const auto &[name, root] : configs)
      out << "unset(" << name << "_DIR CACHE)\nunset(" << name << "_DIR)\n"
          << "find_package(" << name << " CONFIG REQUIRED PATHS "
          << bracket(root.generic_string()) << " NO_DEFAULT_PATH)\n";
    for (const auto &package : result.cmakePackages)
      for (const auto &target : package.exportedTargets)
        out << "if(NOT TARGET " << target << ")\n  message(FATAL_ERROR " << bracket(
          "package config " + package.configName + " did not declare required target " + target)
          << ")\nendif()\n";

    // Standard remains an optional installed SDK interface target for plain C++.
    out << "set(_vix_selected_sdk_prefix \"$ENV{VIX_SELECTED_SDK_PREFIX}\")\n"
           "if(NOT _vix_selected_sdk_prefix STREQUAL \"\")\n"
           "  get_filename_component(_vix_selected_vix_dir "
           "\"${_vix_selected_sdk_prefix}/lib/cmake/Vix\" ABSOLUTE)\n"
           "  if(NOT DEFINED Vix_DIR OR Vix_DIR STREQUAL \"\" OR Vix_DIR MATCHES \"-NOTFOUND$\" "
           "OR\n"
           "     (DEFINED VIX_SELECTED_SDK_PREFIX AND\n"
           "      Vix_DIR STREQUAL \"${VIX_SELECTED_SDK_PREFIX}/lib/cmake/Vix\"))\n"
           "    set(Vix_DIR \"${_vix_selected_vix_dir}\" CACHE PATH "
           "\"Vix SDK selected by the running installation\" FORCE)\n"
           "    set(VIX_SELECTED_SDK_PREFIX \"${_vix_selected_sdk_prefix}\" CACHE PATH "
           "\"Vix SDK prefix selected by Vix\" FORCE)\n"
           "  else()\n"
           "    message(STATUS \"Preserving explicitly configured Vix_DIR: ${Vix_DIR}\")\n"
           "  endif()\n"
           "endif()\n";
    std::set<std::string> requiredSdkComponents;
    for (const auto &entry : result.resolvedTargets)
      for (const auto &requirement : entry.target.sdkRequirements)
      {
        const auto *component = find_sdk_component(requirement.component);
        if (!component)
        {
          issue(result, PackageBuildGraphIssueCode::invalid_project,
                entry.buildName, "unknown SDK component: " + requirement.component);
          return result;
        }
        requiredSdkComponents.insert(std::string{component->cmakeComponent});
      }
    if (requiredSdkComponents.empty())
      out << "find_package(Vix CONFIG QUIET COMPONENTS Standard)\n";
    else
    {
      if (requiredSdkComponents.contains("TLSExperimental") ||
          requiredSdkComponents.contains("HTTPSTLSExperimental"))
        out << "if(NOT _vix_selected_sdk_prefix STREQUAL \"\" AND\n"
               "   EXISTS \"${_vix_selected_sdk_prefix}/include/openssl/opensslv.h\")\n"
               "  set(OPENSSL_ROOT_DIR \"${_vix_selected_sdk_prefix}\" CACHE PATH \"OpenSSL managed by the selected Vix SDK\" FORCE)\n"
               "  unset(OPENSSL_CRYPTO_LIBRARY CACHE)\n"
               "  unset(OPENSSL_SSL_LIBRARY CACHE)\n"
               "  unset(OPENSSL_INCLUDE_DIR CACHE)\n"
               "endif()\n";
      out << "find_package(Vix CONFIG REQUIRED COMPONENTS";
      for (const auto &component : requiredSdkComponents)
        out << " " << component;
      out << ")\n";
    }

    for (const auto &entry : result.resolvedTargets)
      append_target(out, entry.target, entry.sourceRoot, entry.buildName,
                    entry.projectStandard, result, diagnosticMode);
    if (!result.valid()) return result;
    for (const auto &target : project.targets)
      out << "if(TARGET vix::vix_standard)\n  target_link_libraries(" << target.name << " "
          << (target.kind == TargetKind::interface_library ? "INTERFACE" : "PRIVATE")
          << " vix::vix_standard)\nendif()\n";
    for (const auto &entry : result.resolvedTargets)
      for (const auto &use : entry.resolvedUses)
        out << "target_link_libraries(" << entry.buildName << " "
            << visibility_name(use.visibility) << " " << use.target << ")\n";
    for (const auto &entry : result.resolvedTargets)
      for (const auto &requirement : entry.target.sdkRequirements)
      {
        const auto *component = find_sdk_component(requirement.component);
        const auto visibility = entry.target.kind == TargetKind::interface_library
            ? UsageVisibility::interface_ : requirement.visibility;
        out << "target_link_libraries(" << entry.buildName << " "
            << visibility_name(visibility) << " " << component->cmakeTarget
            << ")\n";
      }

    if (!project.tests.empty())
    {
      out << "enable_testing()\n";
      for (const auto &test : project.tests)
      {
        if (test.expectedExitCode != 0)
        {
          // WILL_FAIL accepts any nonzero status. A small CMake adapter keeps
          // the declared exact status and rejects crashes and timeouts too.
          // The program path is supplied at invocation, so the adapter is
          // configuration independent. Keep it in CMake's private namespace.
          const auto filename = "CMakeFiles/vix-native-tests/" + sha256_hex(test.name + "\n" + test.target) + ".cmake";
          std::string script{"execute_process(COMMAND"};
          for (const auto &argument : test.runner) script += " " + script_test_argument(argument);
          script += " \"${VIX_TEST_PROGRAM}\"";
          for (const auto &argument : test.arguments) script += " " + script_test_argument(argument);
          if (test.timeout && test.timeout->count() > 0) script += " TIMEOUT " + test_seconds(*test.timeout);
          script += " RESULT_VARIABLE observed)\nif(NOT observed STREQUAL \"" +
              std::to_string(test.expectedExitCode) + "\")\n  message(FATAL_ERROR \"Expected exit " +
              std::to_string(test.expectedExitCode) + ", observed '${observed}'\")\nendif()\n";
          out << "file(GENERATE OUTPUT \"${CMAKE_CURRENT_BINARY_DIR}/" << filename << "\" CONTENT " << bracket(script) << ")\n";
          out << "add_test(NAME " << bracket(test.name) << " COMMAND ";
          if (!test.environment.empty())
          {
            // Set the observer's inherited environment outside execute_process.
            // An env proxy inside it would turn a program signal into an exit
            // status, potentially satisfying a declared expected failure.
            out << "${CMAKE_COMMAND} -E env ";
            for (const auto &[name, value] : test.environment)
              out << literal_test_argument(name + "=" + value) << " ";
            out << "-- ";
          }
          out << "${CMAKE_COMMAND} \"-DVIX_TEST_PROGRAM:STRING=$<TARGET_FILE:" << test.target << ">\" -P "
              << "\"${CMAKE_CURRENT_BINARY_DIR}/" << filename << "\")\n";
          if (test.runSerial)
            out << "set_tests_properties(" << bracket(test.name) << " PROPERTIES RUN_SERIAL TRUE)\n";
          continue;
        }
        out << "add_test(NAME " << bracket(test.name) << " COMMAND ";
        if (!test.environment.empty())
        {
          out << "${CMAKE_COMMAND} -E env ";
          for (const auto &[name, value] : test.environment)
            out << literal_test_argument(name + "=" + value) << " ";
          out << "-- ";
        }
        for (const auto &argument : test.runner) out << literal_test_argument(argument) << " ";
        out << "$<TARGET_FILE:" << test.target << ">";
        for (const auto &argument : test.arguments)
          out << " " << literal_test_argument(argument);
        out << ")\n";
        if (test.timeout)
          out << "set_tests_properties(" << bracket(test.name) << " PROPERTIES TIMEOUT " << test_seconds(*test.timeout) << ")\n";
        if (test.runSerial)
          out << "set_tests_properties(" << bracket(test.name) << " PROPERTIES RUN_SERIAL TRUE)\n";
        if (test.skipExitCode)
          out << "set_tests_properties(" << bracket(test.name) << " PROPERTIES SKIP_RETURN_CODE " << *test.skipExitCode << ")\n";
      }
    }
    result.cmakeLists = out.str();
    return result;
  }
  PackageBuildGraphResult generate_package_build_graph(const NativeProject &project,
    PackageBuildGraphResult result, vix::engine::SanitizerMode diagnosticMode)
  {
    if (!vix::engine::native::has_native_feature_configuration(project))
      return generate_package_build_graph_impl(project, std::move(result), diagnosticMode);
    auto configured = vix::engine::native::configure_native_features(project);
    if (!configured.valid())
    {
      issue(result, PackageBuildGraphIssueCode::invalid_project, project.name,
          "native feature configuration: " + configured.validation.issues.front().message);
      return result;
    }
    return generate_package_build_graph_impl(NativeProject{std::move(*configured.project)}, std::move(result), diagnosticMode);
  }

} // namespace vix::cli::project::native
