#include <vix/cli/project/native/CanonicalHash.hpp>
#include <vix/cli/project/native/PackageBuildGraph.hpp>
#include <vix/cli/project/native/PackageContentDigest.hpp>
#include <vix/cli/project/native/ProjectLockState.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeTargetResolution.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::cli::project::native;
namespace
{
  void require(bool value, const char *message)
  { if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix package platform " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim package platform fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &file, std::string_view bytes)
  { fs::create_directories(file.parent_path()); std::ofstream out(file, std::ios::binary); out << bytes; require(out.good(), "fixture write failed"); }
  bool missing_source(const n::PackageBuildGraphResult &graph)
  { return !graph.valid() && std::any_of(graph.issues.begin(), graph.issues.end(), [](const auto &issue) {
      return issue.message.find("source file does not exist") != std::string::npos; }); }
}
int main()
{
  try
  {
    Root temporary;
    const auto root = temporary.path / "app", package = temporary.path / "package";
    write(root / "main.cpp", "int main(){return 0;}\n");
    write(root / "companion.cpp", "int main(){return 0;}\n");
    const auto companionProject = n::parse_native_manifest_text("format=2\n[project]\nname='companion-owner'\n"
        "[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\nartifact-uses=[{target='companion',when={os=['linux']}}]\n"
        "[[targets]]\nname='companion'\nkind='executable'\nsources=['companion.cpp']\n");
    require(companionProject.valid(), "companion provider fixture rejected");
    n::Lockfile companionLock;
    companionLock.rootRequirementsDigest = n::project_requirements_digest(*companionProject.value);
    const auto companionGraph = n::resolve_package_build_graph(*companionProject.value, root, companionLock, {});
    require(companionGraph.valid() && companionGraph.resolvedTargets.size() == 2 &&
        vix::engine::native::resolve_native_target_bindings(companionGraph.resolvedTargets).valid(),
        "package adapter did not preserve complete companion source-owner bindings");
    const auto companionBridge = n::generate_package_build_graph(*companionProject.value, root, companionLock, {});
    require(!companionBridge.valid() && std::any_of(companionBridge.issues.begin(), companionBridge.issues.end(), [](const auto &issue) {
        return issue.message.find("artifact availability dependencies") != std::string::npos;
      }), "CMake bridge silently discarded an unsupported companion requirement");
    const auto systemProject = n::parse_native_manifest_text("format=2\n[project]\nname='system-bridge'\n"
        "[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\nsystem={private=['dynamic-loader']}\n");
    require(systemProject.valid(), "system bridge fixture rejected");
    n::Lockfile systemLock;
    systemLock.rootRequirementsDigest = n::project_requirements_digest(*systemProject.value);
    const auto systemBridge = n::generate_package_build_graph(*systemProject.value, root, systemLock, {});
    require(systemBridge.valid() && systemBridge.cmakeLists &&
        systemBridge.cmakeLists->find("target_link_libraries(app PRIVATE ${CMAKE_DL_LIBS})") != std::string::npos &&
        systemBridge.cmakeLists->find("A dynamic-loader system capability requires Linux, macOS or Android") != std::string::npos &&
        systemBridge.cmakeLists->find("A Windows system capability") == std::string::npos,
        "CMake bridge lost target-owned dynamic loader discovery or classified it as Windows");
    auto skipProject = *systemProject.value;
    n::TestRegistration skipTest{"skip", "app"}; skipTest.skipExitCode = 77; skipTest.runSerial = true;
    skipProject.tests.push_back(skipTest);
    n::Lockfile skipLock; skipLock.rootRequirementsDigest = n::project_requirements_digest(skipProject);
    const auto skipBridge = n::generate_package_build_graph(skipProject, root, skipLock, {});
    require(skipBridge.valid() && skipBridge.cmakeLists &&
        skipBridge.cmakeLists->find("SKIP_RETURN_CODE 77") != std::string::npos &&
        skipBridge.cmakeLists->find("RUN_SERIAL TRUE") != std::string::npos,
        "CMake bridge lost direct skip observation or serial execution");
    skipProject.tests.front().environment = {{"VIX_TEST_POLICY", "one"}};
    const auto proxySkip = n::generate_package_build_graph(skipProject, root, skipLock, {});
    require(!proxySkip.valid() && std::any_of(proxySkip.issues.begin(), proxySkip.issues.end(), [](const auto &issue) {
        return issue.message.find("native Engine process observation") != std::string::npos;
      }), "CMake environment proxy could turn a child signal into a normal skip status");
    skipProject.tests.front().environment.clear(); skipProject.tests.front().expectedExitCode = 17;
    require(!n::generate_package_build_graph(skipProject, root, skipLock, {}).valid(), "CMake nonzero adapter silently lost a skip outcome");
    skipProject.tests.front().expectedExitCode = 0; skipProject.tests.front().skipExitCode.reset();
    skipProject.tests.front().operatingSystems = {vix::engine::native::NativeOperatingSystem::linux_};
    require(!n::generate_package_build_graph(skipProject, root, skipLock, {}).valid(), "CMake projection guessed native host test eligibility");
    const auto project = n::parse_native_manifest_text(R"(format=2
[project]
name="consumer"
[[packages]]
alias="dep"
source="registry"
registry="vix"
publisher="test"
name="platform-provider"
requirement={exact="1.0.0"}
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[targets.package-uses]]
package="dep"
target="core"
visibility="private"
)");
    require(project.valid(), "fixture root manifest rejected");
    n::CanonicalPackageTree tree;
    const auto add = [&](std::string name, std::string_view text) {
      n::CanonicalPackageEntry entry; entry.path = std::move(name);
      for (const char value : text) entry.content.push_back(static_cast<std::byte>(static_cast<unsigned char>(value)));
      write(package / entry.path, text); tree.entries.push_back(std::move(entry));
    };
    add("vix.package.toml", R"(format=1
[package]
source="registry"
registry="vix"
publisher="test"
name="platform-provider"
version="1.0.0"
[integration]
type="native-vix"
include-roots=["include"]
[[exports]]
name="core"
project-target="provider"
)");
    add("vix.toml", R"(format=2
[project]
name="platform-provider"
[[targets]]
name="provider"
kind="static"
includes={public=["include"]}
[[targets.source-groups]]
sources=["src/provider.cpp"]
when={os=["android"],architecture=["aarch64"],android-api-min=21}
[[targets.source-groups]]
sources=["missing-host.cpp"]
when={os=["linux","windows","macos","wasi"]}
)");
    add("include/provider.hpp", "int provider();\n");
    add("src/provider.cpp", "int provider(){return 41;}\n");
    const auto canonical = n::canonicalize_package_content_tree(tree);
    require(canonical.valid(), "fixture content canonicalization failed");
    const auto verified = n::CanonicalPackageContentVerifier{}.verify(
        std::make_shared<n::CanonicalPackageContentCandidate>(tree), *canonical.contentId);
    require(verified.valid(), "fixture content verification failed");
    const n::RegistryPackageIdentity identity{"vix", "test", "platform-provider"};
    const n::Version version{1, 0, 0, {}};
    n::RegistryLockNode node;
    node.identity = identity; node.version = version;
    node.id = n::registry_node_id({identity, version}); node.contentDigest = verified.value->id().digest();
    n::Lockfile lock;
    lock.rootRequirementsDigest = n::project_requirements_digest(*project.value);
    lock.roots.push_back({"dep", n::NormalizedDeclaredRegistry{identity, n::ExactVersion{version}}, node.id});
    lock.nodes.emplace_back(node);
    const std::vector<n::MaterializedLockedPackage> materialized{{node.id, verified.value->id(), package}};
    const auto platform = vix::engine::native::native_source_platform_from_compiler_target("aarch64-linux-android21");
    const auto graph = n::resolve_package_build_graph(*project.value, root, lock, materialized,
        n::RootImportAvailability::deferred_to_native_plan, &platform);
    if (!graph.valid()) for (const auto &issue : graph.issues) std::cerr << issue.message << '\n';
    require(graph.valid() && graph.resolvedTargets.size() == 2 && !graph.cmakeLists, "package graph selected host sources for Android");
    const auto host = vix::engine::native::native_source_platform_from_compiler_target("x86_64-linux-gnu");
    require(missing_source(n::resolve_package_build_graph(*project.value, root, lock, materialized,
        n::RootImportAvailability::deferred_to_native_plan, &host)), "host context ignored its required missing source");
    fs::remove(package / "src/provider.cpp");
    require(missing_source(n::resolve_package_build_graph(*project.value, root, lock, materialized,
        n::RootImportAvailability::deferred_to_native_plan, &platform)), "verified old identity bypassed current source availability");
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
