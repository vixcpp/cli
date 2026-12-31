#include "../../engine/src/CompilerToolQueryDirectory.hpp"
#include "../src/project/native/NativePackageBuildStorage.hpp"
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vix/cli/project/native/CanonicalHash.hpp>
// The injected transport seeds the real canonical store once. All subsequent
// builds use the production offline acquisition/materialization path, without
// preparePackages hooks. This does not qualify a live Registry service.
#include <vix/cli/project/native/NativeDevelopmentRuntime.hpp>
#include <vix/cli/project/native/NativePackageInstall.hpp>
#include <vix/cli/project/native/PackageBuildGraph.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/Process.hpp>
#include <vix/env/GetNative.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;
namespace p = vix::cli::project::native;
namespace e = vix::engine;
namespace n = vix::engine::native;
namespace
{
  void require(bool value, const std::string &message)
  {
    if (!value)
      throw std::runtime_error(message);
  }
  void write(const fs::path &file, const std::string &bytes)
  {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary);
    out << bytes;
    require(out.good(), "fixture write failed");
  }
  std::string read(const fs::path &file)
  {
    std::ifstream in(file, std::ios::binary);
    require(in.good(), "fixture read failed");
    return {std::istreambuf_iterator<char>(in), {}};
  }
  struct Environment
  {
    std::vector<std::pair<std::string, std::optional<fs::path::string_type>>> old;
    static bool assign(const std::string &name, const std::optional<fs::path::string_type> &value)
    {
#ifdef _WIN32
      const std::wstring key{name.begin(), name.end()};
      return SetEnvironmentVariableW(key.c_str(), value ? value->c_str() : nullptr) != 0 ||
             (!value && GetLastError() == ERROR_ENVVAR_NOT_FOUND);
#else
      return value ? setenv(name.c_str(), value->c_str(), 1) == 0 : unsetenv(name.c_str()) == 0;
#endif
    }
    void preserve(const std::string &name)
    {
      const auto value = vix::env::get_native(name);
      old.emplace_back(name, value ? std::optional{value.value()} : std::nullopt);
    }
    void set(const std::string &name, const fs::path &value)
    {
      require(assign(name, value.native()), "cannot set private package fixture environment");
    }
    void unset(const std::string &name)
    {
      require(assign(name, {}), "cannot clear private package fixture environment");
    }
    ~Environment()
    {
      for (const auto &[name, value] : old)
        if (!assign(name, value))
          std::abort();
    }
  };
  struct Registry final : p::RegistryPackageContentSource
  {
    std::string bytes;
    unsigned calls = 0;
    p::RegistryPackageContentSourceResult acquire(const p::RegistryContentLocation &,
                                                  const p::RegistryPackageContentRequest &) override
    {
      ++calls;
      return {p::RegistryPackageContentSourceStatus::available, bytes, {}};
    }
  };
  struct Git final : p::GitPackageContentSource
  {
    unsigned calls = 0;
    p::GitPackageContentSourceResult acquire(const p::GitPackageContentRequest &) override
    {
      ++calls;
      return {};
    }
  };
  p::CanonicalPackageEntry entry(std::string path, std::string bytes)
  {
    p::CanonicalPackageEntry result;
    result.path = std::move(path);
    for (const auto c : bytes)
      result.content.push_back(static_cast<std::byte>(static_cast<unsigned char>(c)));
    return result;
  }
} // namespace
static void qualify_native_shared_package_build(bool shared)
{
  n::detail::CompilerToolQueryDirectory fixture;
  require(!fixture.path.empty(), "cannot create isolated package fixture");
  const auto root = fixture.path;
  Environment environment;
  for (const auto *name :
       {"HOME", "USERPROFILE", "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "CC", "CXX",
        "AR", "VIX_SELECTED_SDK_PREFIX", "VIX_NATIVE_ENGINE_PLANNER", "CXXFLAGS", "CPPFLAGS", "LDFLAGS"})
    environment.preserve(name);
  environment.set("HOME", root / "home");
  environment.set("USERPROFILE", root / "home");
  environment.set("XDG_CACHE_HOME", root / "cache");
  environment.set("XDG_STATE_HOME", root / "state");
  environment.set("XDG_CONFIG_HOME", root / "config");
  environment.set("XDG_DATA_HOME", root / "data");
  environment.set("VIX_SELECTED_SDK_PREFIX", root / "unused SDK must not be selected");
  environment.set("VIX_NATIVE_ENGINE_PLANNER", fs::path{"1"});
  const std::string cxx = VIX_ENGINE_TEST_COMPILER, cc = VIX_ENGINE_TEST_C_COMPILER;
  environment.set("CXX", fs::path{std::u8string{cxx.begin(), cxx.end()}});
  environment.set("CC", fs::path{std::u8string{cc.begin(), cc.end()}});
  for (const auto *name : {"AR", "CXXFLAGS", "CPPFLAGS", "LDFLAGS"})
    environment.unset(name);
  const std::string declaration = R"(format=2
[project]
name="four-project-consumer"
cxx-standard="c++20"
[[packages]]
alias="library"
source="registry"
registry="vix"
publisher="phase-nine"
name="shared-fixture"
requirement={exact="1.0.0"}
[[targets]]
name="app"
kind="executable"
output-name="app"
sources=["main.cpp"]
[[targets.package-uses]]
package="library"
target="core"
visibility="private"
)";
  const auto project = p::parse_native_manifest_text(declaration);
  require(project.valid(), "fixture manifest rejected");
  p::CanonicalPackageTree tree;
  std::string libraryManifest = R"(format=2
[project]
name="shared-fixture"
cxx-standard="c++20"
[[targets]]
name="library"
kind="static"
sources=["src/value.cpp"]
includes={public=["include"]}
)";
  if (shared)
  {
    const auto kind = libraryManifest.find("kind=\"static\"");
    require(kind != std::string::npos, "static fixture target declaration missing");
    libraryManifest.replace(kind, std::string_view{"kind=\"static\""}.size(), "kind=\"shared\"");
    libraryManifest += "definitions={private=[\"SHARED_FIXTURE_BUILD\"],public=[\"SHARED_FIXTURE\"]}\n";
  }
  tree.entries.push_back(entry("vix.toml", libraryManifest));
  tree.entries.push_back(entry("vix.package.toml", R"(format=1
[package]
source="registry"
registry="vix"
publisher="phase-nine"
name="shared-fixture"
version="1.0.0"
[integration]
type="native-vix"
include-roots=["include"]
[[exports]]
name="core"
project-target="library"
)"));
  tree.entries.push_back(entry("include/shared_value.hpp", R"(#pragma once
#if defined(_WIN32) && defined(SHARED_FIXTURE)
#if defined(SHARED_FIXTURE_BUILD)
#define FIXTURE_API __declspec(dllexport)
#else
#define FIXTURE_API __declspec(dllimport)
#endif
#else
#define FIXTURE_API
#endif
FIXTURE_API int shared_value();
)"));
  tree.entries.push_back(entry("src/value.cpp", "#ifdef ROOT_ONLY\n#error consumer options leaked into "
                                                "package\n#endif\n#include <shared_value.hpp>\nint "
                                                "shared_value(){return 42;}\n"));
  const auto content = p::canonicalize_package_content_tree(tree);
  require(content.valid(), "canonical fixture content rejected");
  const p::RegistryPackageIdentity identity{"vix", "phase-nine", "shared-fixture"};
  const p::Version version{1, 0, 0, std::nullopt};
  p::RegistryLockNode node;
  node.identity = identity;
  node.version = version;
  node.contentDigest = content.contentId->digest();
  node.id = p::registry_node_id({identity, version});
  p::Lockfile lock;
  lock.rootRequirementsDigest = p::project_requirements_digest(*project.value);
  lock.nodes.push_back(node);
  lock.roots.push_back({"library", p::NormalizedDeclaredRegistry{identity, p::ExactVersion{version}}, node.id});
  const auto lockText = p::serialize_lockfile(lock);
  require(lockText.valid(), "fixture lock rejected");
  Registry registry;
  registry.bytes = *content.canonicalBytes;
  Git git;
  auto directory = p::build_registry_directory({{"vix", {{"fixture-metadata"}}, {{"fixture-content"}}}});
  require(directory.valid(), "fixture Registry directory rejected");
  const e::ArtifactCachePaths placement{root / "placement-only"};
  const auto original = p::detail::native_package_build_storage(lock, placement);
  require(original.valid(), "valid locked graph has no shared storage placement");
  auto otherConsumer = lock;
  otherConsumer.rootRequirementsDigest = p::sha256_digest("different consumer requirements");
  require(p::detail::native_package_build_storage(otherConsumer, placement).states == original.states,
          "consumer requirement identity changed the package build context");
  auto unrelated = node;
  unrelated.identity.name = "unrelated";
  unrelated.id = p::registry_node_id({unrelated.identity, unrelated.version});
  otherConsumer.nodes.push_back(unrelated);
  const auto isolated = p::detail::native_package_build_storage(otherConsumer, placement);
  require(isolated.valid() && isolated.states.at(node.id) == original.states.at(node.id),
          "an unrelated package changed the existing dependency context");
  std::get<p::RegistryLockNode>(otherConsumer.nodes.front()).dependencies.push_back({"transitive", unrelated.id});
  const auto transitive = p::detail::native_package_build_storage(otherConsumer, placement);
  require(transitive.valid() && transitive.states.at(node.id) != original.states.at(node.id),
          "transitive dependency identity was omitted from shared storage placement");
  std::get<p::RegistryLockNode>(otherConsumer.nodes.back()).contentDigest =
      p::sha256_digest("different transitive contents");
  require(p::detail::native_package_build_storage(otherConsumer, placement).states.at(node.id) !=
              transitive.states.at(node.id),
          "transitive canonical content mutation reused the old context");
  otherConsumer.nodes.pop_back();
  require(!p::detail::native_package_build_storage(otherConsumer, placement).valid(),
          "missing locked dependency produced an apparently valid shared context");
  require(!fs::exists(placement.buildCacheRoot), "storage placement unexpectedly wrote cache contents");
  p::FilesystemPackageContentStore store(p::package_content_store_path());
  const auto prepare = [&](unsigned index)
  {
    const auto consumer = root / ("consumer-" + std::to_string(index));
    write(consumer / "vix.toml", declaration);
    write(consumer / "vix.lock", *lockText.text);
    write(consumer / "main.cpp", "#include <shared_value.hpp>\n#include <cstdio>\nint "
                                 "main(){std::printf(\"%d\\n\",shared_value());}\n");
    return consumer;
  };
  const auto seed = prepare(0);
  const auto installed = p::install_native_project_packages(
      seed, p::AcquisitionMode::online, *directory.value, registry, git, store, p::package_materialization_root(seed));
  require(installed.valid(),
          installed.issues.empty() ? "canonical fixture acquisition failed" : installed.issues.front().message);
  for (unsigned index = 0; index < 4; ++index)
  {
    const auto consumer = index == 0 ? seed : prepare(index);
    std::size_t planned = 0, started = 0, packageStarted = 0;
    p::NativeDevelopmentHooks hooks;
    hooks.showInternalTaskIdentities = true;
    hooks.planReady = [&](std::size_t count) { planned = count; };
    hooks.engineEvent = [&](const e::Event &event)
    {
      if (event.kind == e::EventKind::TaskStarted)
      {
        ++started;
        if (!event.taskId.starts_with("compile:app:") && event.taskId != "link:app")
          ++packageStarted;
      }
    };
    const auto build = [&](const n::NativeBuildControls *controls = nullptr, std::string_view preset = "release")
    {
      planned = started = packageStarted = 0;
      auto result = p::build_native_project(consumer, std::string{"app"}, 1, preset, p::AcquisitionMode::offline,
                                            &hooks, e::SanitizerMode::None, false, controls);
      require(result.exitCode == 0, result.diagnostic + "\n" + result.output + result.stderrOutput);
      return result;
    };
    const auto run = [&](const p::NativeDevelopmentResult &result)
    {
      require(result.artifactPath.has_value(), "CLI consumer artifact missing");
      e::process::Command command;
      const auto bytes = result.artifactPath->generic_u8string();
      command.argv = {std::string{bytes.begin(), bytes.end()}};
      const auto ran = e::process::execute(command);
      require(ran.success() && ran.output == "42\n", "CLI consumer ran stale package bytes");
    };
    const auto cold = build();
    run(cold);
    require(started == (index == 0 ? 4u : 2u) && planned == started && packageStarted == (index == 0 ? 2u : 0u),
            "automatic CLI builds repeated package work or lost shared-task "
            "events");
    const auto warm = build();
    run(warm);
    require(started == 0 && planned == 0 && warm.upToDateTarget.has_value(), "warm CLI build did new work");
    write(consumer / "main.cpp", read(consumer / "main.cpp") + "// consumer-only edit\n");
    const auto edited = build();
    run(edited);
    require(packageStarted == 0, "consumer source edit rebuilt a package");
    if (index == 3)
    {
      fs::remove_all(consumer / ".vix");
      const auto rematerialized = build();
      run(rematerialized);
      require(packageStarted == 0, "local cleanup removed globally compiled package state");
      n::NativeBuildControls controls;
#ifdef _MSC_VER
      controls.compilerArguments = {"/DROOT_ONLY=1"};
#else
      controls.compilerArguments = {"-DROOT_ONLY=1"};
#endif
      const auto overridden = build(&controls);
      run(overridden);
      require(packageStarted == 0, "temporary consumer flags rebuilt a package");
      const auto debug = build(nullptr, "dev");
      run(debug);
      require(packageStarted == 2, "Debug did not establish its own package compilation/archive context");
      const auto release = build();
      run(release);
      require(packageStarted == 0, "returning to Release lost the compatible shared package context");
    }
    require(read(consumer / "vix.lock") == *lockText.text, "automatic shared builds changed the lockfile");
  }
  require(registry.calls == 1 && git.calls == 0, "shared consumption reacquired verified canonical contents");
  std::cout << "Native package " << (shared ? "shared-library" : "static-library") << " reuse: PASS\n";
}
int run_native_shared_package_build_tests()
try
{
  qualify_native_shared_package_build(false);
  qualify_native_shared_package_build(true);
  std::cout << "Native shared package builds: PASS\n";
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
