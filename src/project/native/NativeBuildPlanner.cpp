#include <vix/cli/project/native/NativeBuildPlanner.hpp>

#include <vix/cli/build/CompilationPolicy.hpp>
#include <vix/cli/build/ToolIdentity.hpp>
#include <vix/cli/project/native/CanonicalHash.hpp>
#include <vix/cli/project/native/Validation.hpp>
#include <vix/cli/project/native/SdkUsage.hpp>
#include <vix/cli/build/ElfDynamicInfo.hpp>
#include <vix/cli/build/StandaloneArtifactPublication.hpp>
#include <vix/cli/util/Fs.hpp>
#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/ObjectCache.hpp>
#include <vix/engine/CompileCommands.hpp>
#include <vix/env/Legacy.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#ifdef VIX_INPUT_FINGERPRINT_METRICS
#include <cstdio>
#endif
#include <fstream>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <system_error>

namespace vix::cli::project::native
{
  namespace fs = std::filesystem;
  namespace
  {
    std::atomic<unsigned long long> operationCounter{0};

#ifdef VIX_INPUT_FINGERPRINT_METRICS
    struct NativePlanningMetrics
    {
      std::atomic<std::uint64_t> includeIdentityRequests{0};
      std::atomic<std::uint64_t> dependencyMatchRequests{0};
      std::atomic<std::uint64_t> olderThanRequests{0};
      std::atomic<std::uint64_t> candidateDirectoryRequests{0};
      std::atomic<std::uint64_t> includeIdentityNs{0};
      std::atomic<std::uint64_t> dependencyMatchNs{0};
      std::atomic<std::uint64_t> olderThanNs{0};
      std::atomic<std::uint64_t> candidateDirectoryNs{0};
      std::atomic<std::uint64_t> planNs{0};

      ~NativePlanningMetrics()
      {
        std::fprintf(stderr,
            "NATIVE_PLANNING_METRICS include_identity_requests=%llu "
            "dependency_match_requests=%llu older_than_requests=%llu "
            "candidate_directory_requests=%llu include_identity_ns=%llu "
            "dependency_match_ns=%llu older_than_ns=%llu "
            "candidate_directory_ns=%llu plan_ns=%llu\n",
            static_cast<unsigned long long>(includeIdentityRequests.load()),
            static_cast<unsigned long long>(dependencyMatchRequests.load()),
            static_cast<unsigned long long>(olderThanRequests.load()),
            static_cast<unsigned long long>(candidateDirectoryRequests.load()),
            static_cast<unsigned long long>(includeIdentityNs.load()),
            static_cast<unsigned long long>(dependencyMatchNs.load()),
            static_cast<unsigned long long>(olderThanNs.load()),
            static_cast<unsigned long long>(candidateDirectoryNs.load()),
            static_cast<unsigned long long>(planNs.load()));
      }
    };

    NativePlanningMetrics &planning_metrics()
    {
      static NativePlanningMetrics metrics;
      return metrics;
    }

    class NativePlanTimer
    {
    public:
      explicit NativePlanTimer(std::atomic<std::uint64_t> &counter)
          : counter_(counter), started_(std::chrono::steady_clock::now()) {}
      ~NativePlanTimer()
      {
        counter_.fetch_add(static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started_).count()),
            std::memory_order_relaxed);
      }
    private:
      std::atomic<std::uint64_t> &counter_;
      std::chrono::steady_clock::time_point started_;
    };

#define VIX_PLAN_COUNT(field) planning_metrics().field.fetch_add(1, std::memory_order_relaxed)
#define VIX_PLAN_CONCAT_IMPL(a, b) a##b
#define VIX_PLAN_CONCAT(a, b) VIX_PLAN_CONCAT_IMPL(a, b)
#define VIX_PLAN_TIMER(field) NativePlanTimer VIX_PLAN_CONCAT(vixPlanTimer, __LINE__){planning_metrics().field}
#else
#define VIX_PLAN_COUNT(field) ((void)0)
#define VIX_PLAN_TIMER(field) ((void)0)
#endif

    std::string command_hash(const std::vector<std::string> &argv)
    {
      std::string material;
      for (const auto &part : argv)
      {
        material += std::to_string(part.size());
        material.push_back(':');
        material += part;
        material.push_back('\n');
      }
      return sha256_hex(material);
    }

    std::string include_directory_identity(const std::vector<fs::path> &paths)
    {
      VIX_PLAN_COUNT(includeIdentityRequests);
      VIX_PLAN_TIMER(includeIdentityNs);
      std::string material;
      for (const auto &path : paths)
      {
        std::error_code ec;
        const auto directory = fs::weakly_canonical(path, ec);
        material += ec ? path.lexically_normal().string() : directory.string();
        material.push_back('=');
        ec.clear();
        const auto changed = fs::last_write_time(path, ec);
        material += ec ? "missing" :
            vix::cli::util::file_time_ticks_decimal(changed);
        material.push_back('\n');
      }
      return material;
    }

    std::vector<fs::path> include_candidate_directories(
        const std::vector<fs::path> &includeDirectories,
        const std::vector<fs::path> &dependencies)
    {
      VIX_PLAN_COUNT(candidateDirectoryRequests);
      VIX_PLAN_TIMER(candidateDirectoryNs);
      std::vector<fs::path> candidates;
      std::set<fs::path> seen(includeDirectories.begin(), includeDirectories.end());
      std::vector<std::string> prefixes;
      prefixes.reserve(includeDirectories.size());
      for (const auto &directory : includeDirectories)
      {
        auto prefix = directory.lexically_normal().generic_string();
        if (!prefix.ends_with('/'))
          prefix.push_back('/');
        prefixes.push_back(std::move(prefix));
      }
      for (const auto &dependency : dependencies)
      {
        const auto dep = dependency.lexically_normal().generic_string();
        for (std::size_t found = 1; found < includeDirectories.size(); ++found)
        {
          if (!dep.starts_with(prefixes[found]))
            continue;
          const auto separator = dep.find_last_of('/');
          if (separator == std::string::npos ||
              separator < prefixes[found].size())
            continue;
          const fs::path parent{dep.substr(prefixes[found].size(),
                                           separator - prefixes[found].size())};
          for (std::size_t earlier = 0; earlier < found; ++earlier)
          {
            const auto candidate =
                (includeDirectories[earlier] / parent).lexically_normal();
            if (seen.insert(candidate).second)
              candidates.push_back(candidate);
          }
        }
      }
      return candidates;
    }

    std::string compiler_environment_identity(std::string_view compiler)
    {
      std::string material;
      for (const char *name : {"PATH", "CPATH", "CPLUS_INCLUDE_PATH",
                               "C_INCLUDE_PATH", "LIBRARY_PATH",
                               "GCC_EXEC_PREFIX", "COMPILER_PATH", "AR"})
      {
        const char *value = vix::env::legacy::getenv(name);
        material += name;
        material.push_back('=');
        if (value)
          material += value;
        material.push_back('\n');
      }
      if (const char *linkFlags = vix::env::legacy::getenv("LDFLAGS");
          linkFlags && *linkFlags)
        material += std::string{"LDFLAGS="} + linkFlags + "\n";
      const char *archiver = vix::env::legacy::getenv("AR");
      material += "archiver_file=" + vix::cli::build::executable_file_identity(
          archiver && *archiver ? archiver : "ar") + "\n";
      std::string linker;
      std::vector<std::string> linkOptions;
      if (const char *flags = vix::env::legacy::getenv("LDFLAGS"); flags && *flags)
      {
        linkOptions = vix::engine::split_compile_command(flags);
        for (const auto &option : linkOptions)
          if (option.rfind("-fuse-ld=", 0) == 0)
          {
            linker = option.substr(sizeof("-fuse-ld=") - 1);
          }
      }
      material += "linker_file=" + vix::cli::build::linker_file_identity(compiler, linker,
          linkOptions) + "\n";
      return material;
    }

    bool older_than(const fs::path &output, const fs::path &input)
    {
      VIX_PLAN_COUNT(olderThanRequests);
      VIX_PLAN_TIMER(olderThanNs);
      std::error_code ec;
      if (!fs::is_regular_file(input, ec) || ec)
        return true;
      const auto outputTime = fs::last_write_time(output, ec);
      if (ec)
        return true;
      const auto inputTime = fs::last_write_time(input, ec);
      return ec || inputTime > outputTime;
    }

    std::string target_artifact_name(TargetKind kind, const std::string &name)
    {
      if (kind == TargetKind::static_library)
        return "lib" + name + ".a";
      if (kind == TargetKind::shared_library)
        return "lib" + name + ".so";
      return name;
    }

    void append_requirements(const NativeProject &project,
                             const std::string &name,
                             std::set<std::string> &visited,
                             std::vector<std::string> &includes,
                             std::vector<std::string> &definitions)
    {
      if (!visited.insert(name).second)
        return;
      const auto found =
          std::find_if(project.targets.begin(), project.targets.end(),
                       [&](const auto &target) { return target.name == name; });
      if (found == project.targets.end())
        return;
      for (const auto &group : found->includes)
        if (group.visibility != UsageVisibility::private_)
          includes.insert(includes.end(), group.paths.begin(),
                          group.paths.end());
      for (const auto &group : found->definitions)
        if (group.visibility != UsageVisibility::private_)
          definitions.insert(definitions.end(), group.values.begin(),
                             group.values.end());
      for (const auto &use : found->uses)
        if (use.visibility != UsageVisibility::private_)
          append_requirements(project, use.target, visited, includes,
                              definitions);
    }

    bool dependency_file_matches(const fs::path &path, const fs::path &source,
                                 const fs::path &object,
                                 std::vector<fs::path> &dependencies)
    {
      VIX_PLAN_COUNT(dependencyMatchRequests);
      VIX_PLAN_TIMER(dependencyMatchNs);
      const auto parsed = vix::engine::read_dependency_file(path);
      if (!parsed || !parsed->valid())
        return false;
      const auto absolute = [](const fs::path &value, const fs::path &base) {
        return (value.is_absolute() ? value : base / value).lexically_normal();
      };
      const auto base = path.parent_path();
      if (absolute(parsed->target, base) != object.lexically_normal())
        return false;
      bool foundSource = false;
      for (const auto &dep : parsed->dependencies)
      {
        const fs::path resolved = absolute(dep, base);
        if (resolved == source.lexically_normal())
        {
          foundSource = true;
          continue;
        }
        std::error_code ec;
        if (!fs::is_regular_file(resolved, ec) || ec)
          return false;
        dependencies.push_back(resolved);
      }
      return foundSource;
    }

    bool write_text(const fs::path &path, std::string_view content)
    {
      std::error_code ec;
      fs::create_directories(path.parent_path(), ec);
      if (ec)
        return false;
      const fs::path temp =
          path.string() + ".tmp-" +
          std::to_string(
              std::chrono::steady_clock::now().time_since_epoch().count()) +
          "-" + std::to_string(operationCounter.fetch_add(1));
      bool written = false;
      {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out)
          return false;
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        out.flush();
        out.close();
        written = out.good();
      }
      if (!written)
      {
        fs::remove(temp, ec);
        return false;
      }
      fs::rename(temp, path, ec);
      if (ec)
      {
        fs::remove(temp, ec);
        return false;
      }
      return true;
    }

    std::optional<std::string> file_content_identity(
        const fs::path &path, const std::string &verifiedHash = {},
        vix::engine::InputFingerprintSession *fingerprints = nullptr)
    {
      if (verifiedHash.empty() && fingerprints)
        return fingerprints->file_content_identity(path);
      std::error_code ec;
      if (!fs::is_regular_file(path, ec) || ec)
        return std::nullopt;
      const auto size = fs::file_size(path, ec);
      if (ec)
        return std::nullopt;
      const auto hash = verifiedHash.empty()
                            ? vix::engine::ObjectCache::file_content_identity(path)
                            : std::optional<std::string>{verifiedHash};
      if (!hash)
        return std::nullopt;
      return std::to_string(size) + ":" + *hash;
    }

    std::string link_input_evidence(
        std::string_view commandSignature,
        const std::vector<NativeBuildPlan::Publication::LinkInput> &inputs,
        const std::vector<std::string> &identities)
    {
      std::vector<std::string> parts{"native-link-inputs-v1",
                                     std::string{commandSignature}};
      for (std::size_t index = 0; index < inputs.size(); ++index)
      {
        parts.push_back(inputs[index].stablePath.lexically_normal().generic_string());
        parts.push_back(identities[index]);
      }
      return command_hash(parts);
    }

    std::string link_publication_record(std::string_view commandSignature,
                                        std::string_view inputEvidence,
                                        std::string_view outputIdentity)
    {
      return "native-link-publication-v1\n" + std::string{commandSignature} +
             "\n" + std::string{inputEvidence} + "\n" +
             std::string{outputIdentity} + "\n";
    }

    bool publish_file(const fs::path &temporary, const fs::path &destination)
    {
      std::error_code ec;
      fs::create_directories(destination.parent_path(), ec);
      if (ec)
        return false;
      fs::rename(temporary, destination, ec);
      return !ec;
    }
  } // namespace

  std::string native_compiler_environment_identity(std::string_view compiler)
  {
    return compiler_environment_identity(compiler);
  }

  static NativeBuildPlan
  plan_native_project_impl(const NativeProject &project, const fs::path &projectRoot,
                      const fs::path &buildRoot, std::string compiler,
                      std::string compilerIdentity, std::string_view profile,
                      vix::engine::SanitizerMode diagnostics,
                      const std::optional<std::string> &requestedTarget,
                      const fs::path &sdkPrefix, bool verifiedGraph,
                      std::string compilerLibstdcxxAbi,
                      const std::set<std::string> &defaultTargets = {})
  {
    VIX_PLAN_TIMER(planNs);
    NativeBuildPlan plan;
    plan.projectRoot = fs::absolute(projectRoot).lexically_normal();
    plan.buildRoot = fs::absolute(buildRoot).lexically_normal();
    plan.compiler = std::move(compiler);
    plan.compilerIdentity = std::move(compilerIdentity);
    plan.requestedTarget = requestedTarget.value_or("");

#if !defined(__linux__)
    plan.issues.emplace_back(
        "native Engine planner is currently qualified for Linux only");
    return plan;
#endif

    if (!verifiedGraph && !project.packages.empty())
      plan.issues.emplace_back(
          "native Engine planner currently requires package-free vix.toml");
    for (const auto &target : project.targets)
      if (!target.packageUses.empty())
        plan.issues.emplace_back("package target use is not yet represented by "
                                 "the native Engine planner: " +
                                 target.name);
    if (!plan.issues.empty())
      return plan;

    std::map<std::string, const NativeTarget *> targets;
    for (const auto &target : project.targets)
      if (!targets.emplace(target.name, &target).second)
        plan.issues.emplace_back("duplicate native target identity: " +
                                 target.name);
    if (!plan.issues.empty())
      return plan;

    const auto rootValidation = verifiedGraph ? ValidationResult{} : validate_native_project(project);
    if (!rootValidation.valid())
    {
      plan.issues.emplace_back(rootValidation.issues.empty()
                                   ? "invalid native project"
                                   : rootValidation.issues.front().message);
      return plan;
    }

    std::set<std::string> selected;
    std::function<void(const std::string &)> select =
        [&](const std::string &name)
    {
      if (!selected.insert(name).second)
        return;
      const auto found = targets.find(name);
      if (found == targets.end())
      {
        plan.issues.emplace_back("native target dependency is missing: " +
                                 name);
        return;
      }
      for (const auto &use : found->second->uses)
        select(use.target);
    };
    if (requestedTarget)
      select(*requestedTarget);
    else
      for (const auto &target : project.targets)
        if (target.kind != TargetKind::interface_library &&
            (defaultTargets.empty() || defaultTargets.contains(target.name)))
          select(target.name);
    if (selected.empty() && plan.issues.empty())
      plan.issues.emplace_back("native project has no buildable targets");
    if (!plan.issues.empty())
      return plan;

    std::optional<NativeSdkUsage> sdkUsage;
    std::vector<std::string> requestedSdkComponents;
    for (const auto &name : selected)
      for (const auto &requirement : targets.at(name)->sdkRequirements)
        requestedSdkComponents.push_back(requirement.component);
    if (!requestedSdkComponents.empty())
    {
      if (sdkPrefix.empty())
      {
        plan.issues.emplace_back("native SDK component requirements need a selected Vix SDK");
        return plan;
      }
      std::string sdkDiagnostic;
      sdkUsage = load_native_sdk_usage(sdkPrefix, requestedSdkComponents,
                                       sdkDiagnostic);
      if (!sdkUsage)
      {
        plan.issues.emplace_back("native SDK usage metadata is unavailable: " + sdkDiagnostic);
        return plan;
      }
      for (const auto &name : selected)
        for (const auto &requirement : targets.at(name)->sdkRequirements)
          if (!sdkUsage->components.contains(requirement.component))
            plan.issues.emplace_back("selected SDK does not provide component " + requirement.component);
      if (!plan.issues.empty())
        return plan;
    }
    plan.sdkUsage = sdkUsage;

    std::error_code ec;
    fs::create_directories(plan.buildRoot, ec);
    if (ec)
    {
      plan.issues.emplace_back("cannot create native Engine build directory: " +
                               ec.message());
      return plan;
    }
    const std::string buildFingerprint = sha256_hex(
        plan.compilerIdentity + "\n" + std::string{profile} + "\n" +
        std::to_string(static_cast<int>(diagnostics)) + "\n" +
        plan.projectRoot.generic_string() + "\n" +
        (sdkPrefix.empty()
             ? std::string{}
             : fs::absolute(sdkPrefix).lexically_normal().generic_string()) +
        "\n" + (sdkUsage ? sdkUsage->fingerprint : std::string{}) +
        "\n" + compiler_environment_identity(plan.compiler));
    plan.configurationIdentity = buildFingerprint;
    const auto operation =
        std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) +
        "-" + std::to_string(operationCounter.fetch_add(1));
    vix::engine::ObjectCache objectCache(plan.buildRoot);
    if (!objectCache.ensure_layout())
    {
      plan.issues.emplace_back("cannot initialize native Engine object cache");
      return plan;
    }
    vix::engine::InputFingerprintSession inputFingerprints;
    const auto compilationPolicy =
        vix::cli::build::resolve_gnu_compilation_policy(profile, diagnostics);
    std::map<std::string, fs::path> artifacts;
    std::map<std::string, fs::path> executionArtifacts;
    std::map<std::string, bool> dirtyTargets;
    std::map<std::string, std::vector<std::string>> compileTaskIds;
    std::set<std::string> visiting;

    std::function<void(const std::string &, std::set<std::string> &,
                       std::vector<std::string> &, std::vector<std::string> &,
                       std::vector<std::string> &)> appendSdkCompile =
        [&](const std::string &componentName, std::set<std::string> &seen,
            std::vector<std::string> &includes,
            std::vector<std::string> &definitions,
            std::vector<std::string> &options)
    {
      if (!sdkUsage || !seen.insert(componentName).second)
        return;
      const auto &component = sdkUsage->components.at(componentName);
      for (const auto &include : component.includes)
        includes.push_back(include.string());
      definitions.insert(definitions.end(), component.definitions.begin(),
                         component.definitions.end());
      options.insert(options.end(), component.compileOptions.begin(),
                     component.compileOptions.end());
      for (const auto &required : component.requiresComponents)
        appendSdkCompile(required, seen, includes, definitions, options);
    };
    std::function<void(const std::string &, std::set<std::string> &,
                       std::set<std::string> &, std::vector<std::string> &,
                       std::vector<std::string> &, std::vector<std::string> &)>
        appendPublicSdkCompile =
            [&](const std::string &name, std::set<std::string> &seenTargets,
                std::set<std::string> &seenComponents,
                std::vector<std::string> &includes,
                std::vector<std::string> &definitions,
                std::vector<std::string> &options)
    {
      if (!seenTargets.insert(name).second)
        return;
      const auto &dependency = *targets.at(name);
      for (const auto &requirement : dependency.sdkRequirements)
        if (requirement.visibility == UsageVisibility::public_)
          appendSdkCompile(requirement.component, seenComponents, includes,
                           definitions, options);
      for (const auto &use : dependency.uses)
        if (use.visibility != UsageVisibility::private_)
          appendPublicSdkCompile(use.target, seenTargets, seenComponents,
                                 includes, definitions, options);
    };

    std::function<bool(const std::string &)> planTarget =
        [&](const std::string &name)
    {
      if (dirtyTargets.contains(name))
        return true;
      if (!visiting.insert(name).second)
      {
        plan.issues.emplace_back("native target dependency cycle at " + name);
        return false;
      }
      const NativeTarget &target = *targets.at(name);
      bool dependencyDirty = false;
      for (const auto &use : target.uses)
      {
        if (!planTarget(use.target))
          return false;
        dependencyDirty = dependencyDirty || dirtyTargets[use.target];
      }

      const fs::path targetOutput =
          plan.buildRoot / target_artifact_name(target.kind, name);
      if (target.kind == TargetKind::interface_library)
      {
        artifacts[name] = fs::path{};
        executionArtifacts[name] = fs::path{};
        dirtyTargets[name] = dependencyDirty;
        visiting.erase(name);
        return true;
      }

      std::vector<fs::path> objects;
      std::map<fs::path, std::string> verifiedObjectHashes;
      bool ownDirty = false;
      std::set<std::string> visitedRequirements;
      std::set<std::string> visitedSdkTargets, visitedSdkComponents;
      std::vector<std::string> includes, definitions;
      std::vector<std::string> sdkCompileOptions;
      for (const auto &group : target.includes)
        includes.insert(includes.end(), group.paths.begin(), group.paths.end());
      for (const auto &group : target.definitions)
        definitions.insert(definitions.end(), group.values.begin(),
                           group.values.end());
      for (const auto &use : target.uses)
        append_requirements(project, use.target, visitedRequirements, includes,
                            definitions);
      for (const auto &requirement : target.sdkRequirements)
        appendSdkCompile(requirement.component, visitedSdkComponents, includes,
                         definitions, sdkCompileOptions);
      for (const auto &use : target.uses)
        appendPublicSdkCompile(use.target, visitedSdkTargets,
                               visitedSdkComponents, includes, definitions,
                               sdkCompileOptions);

      if (sdkUsage &&
          std::any_of(visitedSdkComponents.begin(), visitedSdkComponents.end(),
                      [&](const auto &component) {
                        return sdkUsage->components.at(component).kind != "interface";
                      }))
      {
        if (compilerLibstdcxxAbi != sdkUsage->libstdcxxAbi)
        {
          plan.issues.emplace_back(
              compilerLibstdcxxAbi == "unknown" || compilerLibstdcxxAbi.empty()
                  ? "cannot establish the compiler's libstdc++ ABI for native target " + name
                  : "native target " + name + " uses compiler libstdc++ ABI " +
                        compilerLibstdcxxAbi + " but the selected Vix SDK uses ABI " +
                        sdkUsage->libstdcxxAbi);
          return false;
        }
        constexpr std::string_view abiMacro = "_GLIBCXX_USE_CXX11_ABI";
        for (const auto &definition : definitions)
        {
          if (definition == abiMacro ||
              definition.starts_with(std::string{abiMacro} + "="))
          {
            const auto value = definition == abiMacro
                                   ? std::string{"1"}
                                   : definition.substr(abiMacro.size() + 1);
            if (value != sdkUsage->libstdcxxAbi)
            {
              plan.issues.emplace_back(
                  "native target " + name + " selects libstdc++ ABI " + value +
                  " but the selected Vix SDK uses ABI " + sdkUsage->libstdcxxAbi);
              return false;
            }
          }
        }
      }

      for (std::size_t index = 0; index < target.sources.size(); ++index)
      {
        const fs::path source =
            (plan.projectRoot / target.sources[index]).lexically_normal();
        const std::string ext = source.extension().string();
        if (ext == ".c")
        {
          plan.issues.emplace_back(
              "C sources are not supported by the C++ native Engine planner: " +
              source.string());
          return false;
        }
        const fs::path object =
            plan.buildRoot / "objects" / name /
            (source.filename().string() + "." + std::to_string(index) + ".o");
        fs::create_directories(object.parent_path(), ec);
        if (ec)
        {
          plan.issues.emplace_back("cannot create native object directory: " +
                                   ec.message());
          return false;
        }
        const fs::path depfile = object.string() + ".d";
        std::vector<std::string> argv{plan.compiler};
        std::vector<fs::path> includeDirectories{source.parent_path()};
        const auto standard =
            target.cxxStandard ? target.cxxStandard : project.cxxStandard;
        argv.push_back(standard == CxxStandard::cxx23 ? "-std=c++23"
                                                      : "-std=c++20");
        argv.insert(argv.end(), compilationPolicy.compileOptions.begin(),
                    compilationPolicy.compileOptions.end());
        if (target.kind == TargetKind::static_library ||
            target.kind == TargetKind::shared_library)
          argv.push_back("-fPIC");
        std::set<std::string> seenIncludeDirectories;
        for (const auto &include : includes)
        {
          const auto directory = (plan.projectRoot / include).lexically_normal();
          if (!seenIncludeDirectories.insert(directory.string()).second)
            continue;
          argv.push_back("-I");
          argv.push_back(directory.string());
          includeDirectories.push_back(directory);
        }
        if (!sdkPrefix.empty())
        {
          std::error_code includeError;
          const fs::path sdkInclude =
              fs::absolute(sdkPrefix).lexically_normal() / "include";
          if (fs::is_directory(sdkInclude, includeError) && !includeError &&
              seenIncludeDirectories.insert(sdkInclude.string()).second)
          {
            argv.push_back("-I");
            argv.push_back(sdkInclude.string());
            includeDirectories.push_back(sdkInclude);
          }
        }
        for (const auto &definition : definitions)
          argv.push_back("-D" + definition);
        argv.insert(argv.end(), sdkCompileOptions.begin(),
                    sdkCompileOptions.end());
        argv.insert(argv.end(), {"-MD", "-MP", "-MF", depfile.string(), "-MQ",
                                 object.string(), "-c", source.string(), "-o",
                                 object.string()});
        const std::string includeIdentity =
            include_directory_identity(includeDirectories);
        const std::string cmdHash = sha256_hex(command_hash(argv) + includeIdentity);

        vix::engine::BuildTask cacheTask;
        cacheTask.id = "compile:" + name + ":" + std::to_string(index);
        cacheTask.kind = vix::engine::BuildTaskKind::Compile;
        cacheTask.inputs = {source.string()};
        cacheTask.outputs = {object.string()};
        cacheTask.commandHash = cmdHash;
        std::vector<fs::path> dependencies;
        const bool haveDepfile =
            dependency_file_matches(depfile, source, object, dependencies);
        const auto candidateDirectories =
            include_candidate_directories(includeDirectories, dependencies);
        std::error_code objectTimeError;
        const auto objectModifiedBeforeCache =
            fs::last_write_time(object, objectTimeError);
        bool candidateDirectoryChanged = false;
        if (!objectTimeError)
          for (const auto &candidate : candidateDirectories)
          {
            std::error_code candidateError;
            const auto candidateModified =
                fs::last_write_time(candidate, candidateError);
            if (!candidateError && candidateModified > objectModifiedBeforeCache)
            {
              candidateDirectoryChanged = true;
              break;
            }
          }
        const auto cached = haveDepfile ? objectCache.resolve_compile_task(
                                              cacheTask, source, dependencies,
                                              object, depfile, buildFingerprint,
                                              inputFingerprints)
                                        : vix::engine::ObjectCacheResult{};
        if (!inputFingerprints.valid())
        {
          plan.issues.emplace_back(
              "cannot verify native input while validating the object cache: " +
              source.string());
          return false;
        }
        bool compileDirty = !cached.hit || candidateDirectoryChanged;
        if (!compileDirty)
          for (const auto &dependency : dependencies)
            if (older_than(object, dependency))
            {
              compileDirty = true;
              break;
            }
        if (!compileDirty)
        {
          verifiedObjectHashes.emplace(object, cached.objectContentHash);
          plan.cachedObjects.push_back(source.string());
          objects.push_back(object);
          continue;
        }

        ownDirty = true;
        const auto sourceModifiedBefore = fs::last_write_time(source, ec);
        if (ec)
        {
          plan.issues.emplace_back("cannot snapshot native source before compilation: " +
                                   source.string());
          return false;
        }
        const auto sourceInputHash =
            vix::engine::ObjectCache::compute_input_hash(source, {});
        const auto sourceModifiedAfter = fs::last_write_time(source, ec);
        if (ec || sourceModifiedBefore != sourceModifiedAfter)
        {
          plan.issues.emplace_back("native source changed while creating the build plan: " +
                                   source.string());
          return false;
        }
        const auto dependencyObservationTime = fs::file_time_type::clock::now();
        std::vector<NativeBuildPlan::Publication::DependencySnapshot>
            dependencySnapshots;
        for (const auto &dependency : dependencies)
        {
          const auto modifiedBefore = fs::last_write_time(dependency, ec);
          if (ec)
          {
            plan.issues.emplace_back("cannot snapshot native dependency before compilation: " +
                                     dependency.string());
            return false;
          }
          const auto contentHash =
              vix::engine::ObjectCache::compute_input_hash(dependency, {});
          const auto modifiedAfter = fs::last_write_time(dependency, ec);
          if (ec || modifiedBefore != modifiedAfter)
          {
            plan.issues.emplace_back("native dependency changed while creating the build plan: " +
                                     dependency.string());
            return false;
          }
          dependencySnapshots.push_back(
              {dependency, contentHash, modifiedAfter});
        }
        const fs::path temporaryObject =
            object.string() + ".vix-tmp-" + operation;
        const fs::path temporaryDepfile =
            depfile.string() + ".vix-tmp-" + operation;
        for (std::size_t arg = 0; arg + 1 < argv.size(); ++arg)
        {
          if (argv[arg] == "-MF")
            argv[arg + 1] = temporaryDepfile.string();
          else if (argv[arg] == "-MQ")
            argv[arg + 1] = object.string();
          else if (argv[arg] == "-o")
            argv[arg + 1] = temporaryObject.string();
        }
        const std::string taskId = cacheTask.id;
        vix::engine::BuildTask task;
        task.id = taskId;
        task.kind = vix::engine::BuildTaskKind::Compile;
        task.command = std::move(argv);
        task.commandHash = cmdHash;
        task.workingDirectory = plan.projectRoot;
        task.inputs = {source.string()};
        task.outputs = {temporaryObject.string()};
        plan.tasks.push_back(std::move(task));
        NativeBuildPlan::Publication publication;
        publication.taskId = taskId;
        publication.temporaryPath = temporaryObject;
        publication.finalPath = object;
        publication.temporaryDependencyFile = temporaryDepfile;
        publication.finalDependencyFile = depfile;
        publication.source = source;
        publication.sourceInputHashAtPlan = sourceInputHash;
        publication.sourceModifiedAtPlan = sourceModifiedAfter;
        publication.dependencyObservationTime = dependencyObservationTime;
        publication.dependenciesAtPlan = std::move(dependencySnapshots);
        publication.includeSearchRootsAtPlan = includeDirectories;
        publication.includeDirectoriesAtPlan = includeDirectories;
        publication.includeDirectoriesAtPlan.insert(
            publication.includeDirectoriesAtPlan.end(),
            candidateDirectories.begin(), candidateDirectories.end());
        publication.includeDirectoryIdentityAtPlan =
            include_directory_identity(publication.includeDirectoriesAtPlan);
        publication.commandHash = cmdHash;
        publication.buildFingerprint = buildFingerprint;
        publication.compileObject = true;
        plan.publications.push_back(std::move(publication));
        compileTaskIds[name].push_back(taskId);
        objects.push_back(temporaryObject);
      }

      std::vector<fs::path> linkInputs = objects;
      std::vector<std::string> targetDeps = compileTaskIds[name];
      std::vector<std::string> linkLibraries;
      bool managedRuntimeNeeded = false;
      std::set<std::string> managedRuntimeDirectories;
      std::set<std::string> dependencyTasks(targetDeps.begin(),
                                            targetDeps.end());
      std::set<std::string> sdkLinkStack;
      std::function<void(const std::string &)> appendSdkLink =
          [&](const std::string &componentName)
      {
        if (!sdkUsage)
          return;
        if (!sdkLinkStack.insert(componentName).second)
        {
          plan.issues.emplace_back("SDK component dependency cycle at " +
                                   componentName);
          return;
        }
        const auto &component = sdkUsage->components.at(componentName);
        if (!component.library.empty())
        {
          linkLibraries.push_back(component.library.string());
          if (target.kind != TargetKind::static_library)
            linkInputs.push_back(component.library);
        }
        for (const auto &required : component.requiresComponents)
          appendSdkLink(required);
        for (const auto &managed : component.managedRequirements)
        {
          const auto &library = sdkUsage->managedLibraries.at(managed);
          linkLibraries.push_back(library.string());
          if (target.kind != TargetKind::static_library)
            linkInputs.push_back(library);
          managedRuntimeNeeded = true;
          managedRuntimeDirectories.insert(library.parent_path().string());
        }
        linkLibraries.insert(linkLibraries.end(), component.linkOptions.begin(),
                             component.linkOptions.end());
        sdkLinkStack.erase(componentName);
      };
      std::set<std::string> linkStack;
      std::function<void(const std::string &)> appendLinkDependency =
          [&](const std::string &dependencyName)
      {
        if (!linkStack.insert(dependencyName).second)
        {
          plan.issues.emplace_back(
              "native target dependency cycle while ordering link inputs: " +
              dependencyName);
          return;
        }
        const NativeTarget &dependency = *targets.at(dependencyName);
        if (dependency.kind != TargetKind::interface_library)
        {
          const fs::path depArtifact = executionArtifacts.at(dependencyName);
          if (target.kind != TargetKind::static_library)
          {
            linkInputs.push_back(depArtifact);
            linkLibraries.push_back(depArtifact.string());
            if (dirtyTargets[dependencyName] &&
                dependencyTasks.insert("link:" + dependencyName).second)
              targetDeps.push_back("link:" + dependencyName);
          }
        }
        for (const auto &transitive : dependency.uses)
          if (transitive.visibility != UsageVisibility::private_ ||
              dependency.kind == TargetKind::static_library)
            appendLinkDependency(transitive.target);
        for (const auto &requirement : dependency.sdkRequirements)
          if (requirement.visibility == UsageVisibility::public_ ||
              dependency.kind == TargetKind::static_library)
            appendSdkLink(requirement.component);
        linkStack.erase(dependencyName);
      };
      for (const auto &use : target.uses)
        appendLinkDependency(use.target);
      for (const auto &requirement : target.sdkRequirements)
        appendSdkLink(requirement.component);
      if (!plan.issues.empty())
        return false;
      if (managedRuntimeNeeded && target.kind != TargetKind::static_library)
      {
#if defined(__linux__)
        linkLibraries.push_back("-Wl,-rpath,$ORIGIN/.vix-runtime/" +
                                sdkUsage->fingerprint);
#else
        for (const auto &directory : managedRuntimeDirectories)
          linkLibraries.push_back("-Wl,-rpath," + directory);
#endif
      }

      std::vector<std::string> linkArgv;
      if (target.kind == TargetKind::static_library)
      {
        const char *ar = vix::env::legacy::getenv("AR");
        linkArgv = {ar && *ar ? ar : "ar", "rcs"};
        linkArgv.push_back(targetOutput.string());
        for (const auto &object : objects)
          linkArgv.push_back(object.string());
      }
      else
      {
        linkArgv = {plan.compiler};
        linkArgv.insert(linkArgv.end(), compilationPolicy.linkOptions.begin(),
                        compilationPolicy.linkOptions.end());
        if (target.kind == TargetKind::shared_library)
        {
          linkArgv.push_back("-shared");
          linkArgv.push_back("-Wl,-soname," +
                             target_artifact_name(target.kind, name));
        }
        if (target.kind == TargetKind::executable ||
            target.kind == TargetKind::shared_library)
          linkArgv.push_back("-Wl,-rpath,$ORIGIN");
        for (const auto &object : objects)
          linkArgv.push_back(object.string());
        for (const auto &library : linkLibraries)
          linkArgv.push_back(library);
        // The generated native CMake route passed the caller's LDFLAGS to
        // executable and shared links. Include them in the structured link
        // command so the signature invalidates when that environment changes.
        if (const char *flags = vix::env::legacy::getenv("LDFLAGS"); flags && *flags)
        {
          const auto arguments = vix::engine::split_compile_command(flags);
          linkArgv.insert(linkArgv.end(), arguments.begin(), arguments.end());
        }
        linkArgv.insert(linkArgv.end(), {"-o", targetOutput.string()});
      }
      auto signatureParts = linkArgv;
      for (auto &argument : signatureParts)
      {
        const auto temporary = argument.find(".vix-tmp-");
        if (temporary != std::string::npos)
          argument.erase(temporary);
      }
      signatureParts.push_back(buildFingerprint);
      const std::string signature = command_hash(signatureParts);
      const fs::path signaturePath = targetOutput.string() + ".vix-signature";
      std::vector<NativeBuildPlan::Publication::LinkInput> plannedInputs;
      std::vector<std::string> identitiesAtPlan;
      plannedInputs.reserve(linkInputs.size());
      identitiesAtPlan.reserve(linkInputs.size());
      for (const auto &input : linkInputs)
      {
        NativeBuildPlan::Publication::LinkInput observation;
        observation.actualPath = input;
        observation.stablePath = input;
        for (const auto &publication : plan.publications)
          if (publication.temporaryPath == input)
          {
            observation.stablePath = publication.finalPath;
            break;
          }
        if (observation.stablePath == input)
        {
          const auto verified = verifiedObjectHashes.find(input);
          const auto identity = file_content_identity(
              input, verified == verifiedObjectHashes.end()
                         ? std::string{} : verified->second,
              &inputFingerprints);
          if (!identity)
          {
            plan.issues.emplace_back("cannot inspect native link input: " +
                                     input.string());
            return false;
          }
          observation.contentIdentityAtPlan = *identity;
        }
        identitiesAtPlan.push_back(observation.contentIdentityAtPlan);
        plannedInputs.push_back(std::move(observation));
      }
      std::ifstream signatureInput(signaturePath, std::ios::binary);
      std::string previousSignature{
          std::istreambuf_iterator<char>{signatureInput},
          std::istreambuf_iterator<char>{}};
      // A command-only signature from an older build cannot certify its
      // linked inputs. Rebuild it once with publication evidence.
      bool linkDirty = ownDirty ||
                       (target.kind != TargetKind::static_library &&
                        dependencyDirty);
      if (!linkDirty)
      {
        const auto outputIdentity = file_content_identity(
            targetOutput, {}, &inputFingerprints);
        if (!outputIdentity ||
            previousSignature != link_publication_record(
                signature, link_input_evidence(signature, plannedInputs,
                                               identitiesAtPlan),
                *outputIdentity))
          linkDirty = true;
      }

      artifacts[name] = targetOutput;
      dirtyTargets[name] = linkDirty;
      if (linkDirty)
      {
        const fs::path temporaryOutput =
            targetOutput.string() + ".vix-tmp-" + operation;
        for (std::size_t arg = 0; arg + 1 < linkArgv.size(); ++arg)
          if (linkArgv[arg] == "-o")
            linkArgv[arg + 1] = temporaryOutput.string();
        if (target.kind == TargetKind::static_library && linkArgv.size() > 2)
          linkArgv[2] = temporaryOutput.string();
        vix::engine::BuildTask task;
        task.id = "link:" + name;
        task.kind = target.kind == TargetKind::static_library
                        ? vix::engine::BuildTaskKind::Archive
                        : vix::engine::BuildTaskKind::Link;
        task.command = std::move(linkArgv);
        task.commandHash = signature;
        task.workingDirectory = plan.projectRoot;
        task.deps = std::move(targetDeps);
        for (const auto &input : linkInputs)
          task.inputs.push_back(input.string());
        task.outputs = {temporaryOutput.string()};
        plan.tasks.push_back(std::move(task));
        NativeBuildPlan::Publication publication;
        publication.taskId = "link:" + name;
        publication.temporaryPath = temporaryOutput;
        publication.finalPath = targetOutput;
        publication.commandHash = signature;
        publication.linkInputs = std::move(plannedInputs);
        plan.publications.push_back(std::move(publication));
        executionArtifacts[name] = temporaryOutput;
      }
      else
        executionArtifacts[name] = targetOutput;

      if (target.kind == TargetKind::executable ||
          target.kind == TargetKind::shared_library ||
          target.kind == TargetKind::static_library)
        plan.artifacts.push_back({name, target.kind, targetOutput});
      visiting.erase(name);
      return true;
    };

    for (const auto &name : selected)
      if (!planTarget(name))
        break;
    if (!plan.issues.empty())
    {
      for (const auto &publication : plan.publications)
      {
        std::error_code ignored;
        fs::remove(publication.temporaryPath, ignored);
        if (!publication.temporaryDependencyFile.empty())
          fs::remove(publication.temporaryDependencyFile, ignored);
      }
    }
    return plan;
  }

  NativeBuildPlan plan_native_project(
      const NativeProject &project, const fs::path &projectRoot,
      const fs::path &buildRoot, std::string compiler,
      std::string compilerIdentity, std::string_view profile,
      vix::engine::SanitizerMode diagnostics,
      const std::optional<std::string> &requestedTarget,
      const fs::path &sdkPrefix, std::string compilerLibstdcxxAbi)
  {
    return plan_native_project_impl(project, projectRoot, buildRoot,
        std::move(compiler), std::move(compilerIdentity), profile,
        diagnostics, requestedTarget, sdkPrefix, false,
        std::move(compilerLibstdcxxAbi));
  }

  NativeBuildPlan plan_resolved_native_graph(
      const NativeProject &rootProject, const PackageBuildGraphResult &graph,
      const fs::path &projectRoot, const fs::path &buildRoot,
      std::string compiler, std::string compilerIdentity,
      std::string_view profile, vix::engine::SanitizerMode diagnostics,
      const std::optional<std::string> &requestedTarget,
      const fs::path &sdkPrefix, std::string compilerLibstdcxxAbi)
  {
    NativeBuildPlan invalid;
    if (!graph.valid())
    {
      invalid.issues.emplace_back("verified native package graph is unavailable");
      return invalid;
    }
    NativeProject merged;
    merged.name = rootProject.name;
    merged.cxxStandard = rootProject.cxxStandard;
    merged.tests = rootProject.tests;
    std::set<std::string> identities;
    for (const auto &entry : graph.resolvedTargets)
      identities.insert(entry.buildName);
    for (const auto &entry : graph.resolvedTargets)
    {
      NativeTarget target = entry.target;
      target.name = entry.buildName;
      if (!target.cxxStandard) target.cxxStandard = entry.projectStandard;
      for (auto &source : target.sources)
        source = (entry.sourceRoot / source).lexically_normal().string();
      for (auto &group : target.includes)
        for (auto &include : group.paths)
          include = (entry.sourceRoot / include).lexically_normal().string();
      target.uses = entry.resolvedUses;
      target.packageUses.clear();
      for (const auto &use : target.uses)
        if (!identities.contains(use.target))
          invalid.issues.emplace_back("native Engine planner cannot consume external CMake target: " + use.target);
      merged.targets.push_back(std::move(target));
    }
    if (!invalid.valid()) return invalid;
    return plan_native_project_impl(merged, projectRoot, buildRoot,
        std::move(compiler), std::move(compilerIdentity), profile,
        diagnostics, requestedTarget, sdkPrefix, true,
        std::move(compilerLibstdcxxAbi), [&]
        {
          std::set<std::string> names;
          for (const auto &target : rootProject.targets) names.insert(target.name);
          return names;
        }());
  }

  bool publish_native_plan_outputs(const NativeBuildPlan &plan,
                                   const vix::engine::ExecutionResult &result,
                                   std::string &diagnostic)
  {
    const auto discard_unpublished = [&]
    {
      for (const auto &publication : plan.publications)
      {
        std::error_code ignored;
        fs::remove(publication.temporaryPath, ignored);
        if (!publication.temporaryDependencyFile.empty())
          fs::remove(publication.temporaryDependencyFile, ignored);
      }
    };
    if (result.status != vix::engine::ExecutionStatus::Succeeded)
    {
      diagnostic = result.status == vix::engine::ExecutionStatus::Cancelled
                       ? "native Engine build cancelled"
                       : "native Engine task graph failed";
      discard_unpublished();
      return false;
    }

    vix::engine::ObjectCache cache(plan.buildRoot);
    for (const auto &publication : plan.publications)
    {
      std::error_code ec;
      if (!fs::is_regular_file(publication.temporaryPath, ec) || ec)
      {
        diagnostic = "Engine task did not produce a publishable artifact: " +
                     publication.taskId;
        discard_unpublished();
        return false;
      }
      if (publication.compileObject)
      {
        const auto currentModified = fs::last_write_time(publication.source, ec);
        if (ec || currentModified != publication.sourceModifiedAtPlan ||
            vix::engine::ObjectCache::compute_input_hash(publication.source, {}) !=
                publication.sourceInputHashAtPlan)
        {
          diagnostic = "native source changed during compilation: " +
                       publication.source.string();
          discard_unpublished();
          return false;
        }
        std::vector<fs::path> dependencies;
        if (!fs::is_regular_file(publication.temporaryDependencyFile, ec) ||
            ec ||
            !dependency_file_matches(publication.temporaryDependencyFile,
                                     publication.source, publication.finalPath,
                                     dependencies))
        {
          diagnostic = "compiler dependency evidence is invalid for " +
                       publication.taskId;
          discard_unpublished();
          return false;
        }
        if (include_directory_identity(publication.includeDirectoriesAtPlan) !=
            publication.includeDirectoryIdentityAtPlan)
        {
          diagnostic = "native include search path changed during compilation: " +
                       publication.source.string();
          discard_unpublished();
          return false;
        }
        for (const auto &candidate : include_candidate_directories(
                 publication.includeSearchRootsAtPlan, dependencies))
        {
          if (std::find(publication.includeDirectoriesAtPlan.begin(),
                        publication.includeDirectoriesAtPlan.end(), candidate) !=
              publication.includeDirectoriesAtPlan.end())
            continue;
          const auto modified = fs::last_write_time(candidate, ec);
          if (!ec && modified > publication.dependencyObservationTime)
          {
            diagnostic = "native include search path changed during compilation: " +
                         publication.source.string();
            discard_unpublished();
            return false;
          }
        }
        for (const auto &dependency : dependencies)
        {
          const auto known = std::find_if(
              publication.dependenciesAtPlan.begin(),
              publication.dependenciesAtPlan.end(),
              [&](const auto &snapshot) { return snapshot.path == dependency; });
          const auto modified = fs::last_write_time(dependency, ec);
          if (ec || (known == publication.dependenciesAtPlan.end()
                         ? modified > publication.dependencyObservationTime
                         : modified != known->modified ||
                               vix::engine::ObjectCache::compute_input_hash(
                                   dependency, {}) != known->contentHash))
          {
            diagnostic = "native dependency changed during compilation: " +
                         dependency.string();
            discard_unpublished();
            return false;
          }
        }
      }
    }
    vix::engine::InputFingerprintSession publicationFingerprints;
    std::map<std::string, std::string> linkEvidence;
    for (const auto &publication : plan.publications)
    {
      if (publication.compileObject)
        continue;
      std::vector<std::string> identities;
      identities.reserve(publication.linkInputs.size());
      for (const auto &input : publication.linkInputs)
      {
        const auto identity = file_content_identity(
            input.actualPath, {}, &publicationFingerprints);
        if (!identity ||
            (!input.contentIdentityAtPlan.empty() &&
             *identity != input.contentIdentityAtPlan))
        {
          diagnostic = "native link input changed during build: " +
                       input.stablePath.string();
          discard_unpublished();
          return false;
        }
        identities.push_back(*identity);
      }
      linkEvidence.emplace(publication.taskId,
                           link_input_evidence(publication.commandHash,
                                               publication.linkInputs, identities));
    }
#if defined(__linux__)
    if (plan.sdkUsage && !plan.sdkUsage->managedLibraries.empty())
    {
      bool needsManagedRuntime = false;
      const std::string requiredPath = "$ORIGIN/.vix-runtime/" +
                                       plan.sdkUsage->fingerprint;
      for (const auto &artifact : plan.artifacts)
      {
        if (artifact.kind != TargetKind::executable &&
            artifact.kind != TargetKind::shared_library)
          continue;
        fs::path candidate = artifact.path;
        for (const auto &publication : plan.publications)
          if (publication.finalPath == artifact.path)
          {
            candidate = publication.temporaryPath;
            break;
          }
        std::string inspectionError;
        const auto dynamic = build::inspect_elf_dynamic(candidate, inspectionError);
        if (!dynamic)
        {
          diagnostic = "native artifact runtime inspection failed for " +
                       artifact.target + ": " + inspectionError;
          discard_unpublished();
          return false;
        }
        bool needsArtifactRuntime = false;
        for (const auto &[name, library] : plan.sdkUsage->managedLibraries)
        {
          (void)library;
          if (plan.sdkUsage->managedRuntimeNames.contains(name) &&
              dynamic->needs_library(plan.sdkUsage->managedRuntimeNames.at(name)))
            needsArtifactRuntime = true;
        }
        if (needsArtifactRuntime && !dynamic->has_search_path(requiredPath))
        {
          diagnostic = "native artifact lacks its relative SDK runtime search path: " +
                       artifact.target;
          discard_unpublished();
          return false;
        }
        needsManagedRuntime = needsManagedRuntime || needsArtifactRuntime;
      }
      if (needsManagedRuntime)
      {
        build::SdkRuntimeBundle bundle;
        bundle.sdkFingerprint = plan.sdkUsage->fingerprint;
        for (const auto &[name, library] : plan.sdkUsage->managedLibraries)
        {
          if (plan.sdkUsage->managedRuntimeNames.contains(name))
          {
            bundle.libraries.emplace(plan.sdkUsage->managedRuntimeNames.at(name), library);
            bundle.expectedDigests.emplace(plan.sdkUsage->managedRuntimeNames.at(name),
                                           plan.sdkUsage->managedLibraryDigests.at(name));
          }
        }
        if (!build::publish_sdk_runtime_bundle(plan.buildRoot, bundle, diagnostic))
        {
          discard_unpublished();
          return false;
        }
      }
    }
#endif
    for (const auto &publication : plan.publications)
    {
      std::error_code ec;
      const fs::path signature =
          publication.finalPath.string() + ".vix-signature";
      if (!publication.compileObject)
      {
        // Remove the old evidence before replacing the output. An interrupted
        // publication must leave the next build unable to certify that output.
        fs::remove(signature, ec);
        if (ec)
        {
          diagnostic = "cannot invalidate native target signature: " +
                       signature.string();
          discard_unpublished();
          return false;
        }
      }
      if (!publish_file(publication.temporaryPath, publication.finalPath))
      {
        diagnostic = "Engine task did not produce a publishable artifact: " +
                     publication.taskId;
        discard_unpublished();
        return false;
      }
      if (publication.compileObject)
      {
        if (!fs::is_regular_file(publication.temporaryDependencyFile, ec) ||
            ec ||
            !publish_file(publication.temporaryDependencyFile,
                          publication.finalDependencyFile))
        {
          diagnostic =
              "compiler dependency evidence could not be published for " +
              publication.taskId;
          discard_unpublished();
          return false;
        }
        std::vector<fs::path> dependencies;
        if (!dependency_file_matches(publication.finalDependencyFile,
                                     publication.source, publication.finalPath,
                                     dependencies))
        {
          diagnostic = "compiler dependency evidence is invalid for " +
                       publication.taskId;
          discard_unpublished();
          return false;
        }
        vix::engine::BuildTask cacheTask;
        cacheTask.id = publication.taskId;
        cacheTask.kind = vix::engine::BuildTaskKind::Compile;
        cacheTask.commandHash = publication.commandHash;
        const auto inputHash = vix::engine::ObjectCache::compute_input_hash(
            publication.source, dependencies);
        const auto key = vix::engine::ObjectCache::compute_object_key(
            publication.source, inputHash, publication.commandHash,
            publication.buildFingerprint);
        if (!cache.store(key, publication.source, publication.finalPath,
                         publication.finalDependencyFile, inputHash,
                         publication.commandHash))
        {
          diagnostic = "unable to publish native object cache evidence";
          discard_unpublished();
          return false;
        }
      }
      else
      {
        const auto outputIdentity = file_content_identity(publication.finalPath);
        if (!outputIdentity ||
            !write_text(signature,
                        link_publication_record(publication.commandHash,
                                                linkEvidence.at(publication.taskId),
                                                *outputIdentity)))
        {
          diagnostic = "unable to publish native target signature";
          discard_unpublished();
          return false;
        }
      }
    }
    return true;
  }
} // namespace vix::cli::project::native
