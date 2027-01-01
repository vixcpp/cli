#include "../../engine/src/CompilerToolQueryDirectory.hpp"
#include "../tools/vix-package-source/NativePackageSourceProjection.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/json/json.hpp>

namespace fs = std::filesystem;
namespace p = vix::cli::project::native;
namespace d = p::detail;
namespace e = vix::engine;
namespace n = e::native;
namespace
{
  void require(bool condition, const std::string &message)
  {
    if (!condition)
      throw std::runtime_error(message);
  }
  void write(const fs::path &file, std::string_view bytes)
  {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary);
    out << bytes;
    require(out.good(), "cannot write source package fixture");
  }
  const n::NativeTarget &target(const d::NativePackageSourceProjection &value, std::string_view name)
  {
    const auto found = std::find_if(value.project.targets.begin(), value.project.targets.end(),
                                    [&](const auto &item) { return item.name == name; });
    require(found != value.project.targets.end(), "projected target missing");
    return *found;
  }
  d::NativePackageExternalSource external(std::string alias, std::uint64_t version = 1)
  {
    return {{std::move(alias),
             n::RegistryRequirement{{"vix", "fixture", "foundation"}, n::ExactVersion{{version, 0, 0, {}}}}},
            "core"};
  }
} // namespace
int run_native_package_source_projection_tests()
try
{
  n::detail::CompilerToolQueryDirectory fixture;
  require(!fixture.path.empty(), "cannot claim source package fixture");
  const auto root = fixture.path / fs::path{u8"workspace \u00e9"}, staged = fixture.path / "staged";
  write(root / "vix.toml", R"(format=2
[project]
name="package-workspace"
[[workspace.members]]
name="library"
path="library with spaces"
[[workspace.members]]
name="foundation"
path="foundation"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
includes={private=["."]}
[[targets.local-uses]]
member="library"
target="core"
visibility="private"
[[targets.local-uses]]
member="foundation"
target="foundation"
visibility="private"
[[targets]]
name="unselected"
kind="executable"
default-build=false
sources=["main.cpp"]
[[targets.artifact-uses]]
target="app"
when={os=["windows"]}
)");
  write(root / "main.cpp", "#include <core.hpp>\nint main(){return value()-42;}\n");
  write(root / "library with spaces/vix.toml", R"(format=2
[project]
name="library"
cxx-standard="c++23"
[[targets]]
name="core"
kind="static"
sources=["src/core.cpp"]
includes={public=["include"]}
system={private=["threads"]}
interprocedural-optimization={release=false}
[[targets.platform-requirements]]
when={os=["windows"]}
compile={private={msvc-runtime="dynamic"}}
[[targets.local-uses]]
member="foundation"
target="foundation"
visibility="public"
)");
  write(root / "library with spaces/src/core.cpp",
        "#include <core.hpp>\n#include <foundation.hpp>\nint value(){return foundation();}\n");
  write(root / "library with spaces/include/core.hpp", "#pragma once\nint value();\n");
  write(root / "foundation/vix.toml", R"(format=2
[project]
name="foundation"
c-standard="c17"
[[targets]]
name="foundation"
kind="static"
sources=["src/value.c"]
includes={public=["include"]}
)");
  write(root / "foundation/src/value.c", "#include <foundation.hpp>\nint foundation(void){return 42;}\n");
  write(root / "foundation/include/foundation.hpp", R"(#pragma once
#ifdef __cplusplus
extern "C" {
#endif
int foundation(void);
#ifdef __cplusplus
}
#endif
)");
  const auto loaded = n::load_native_workspace(root);
  require(loaded.valid(), loaded.issues.empty() ? "cannot resolve source workspace" : loaded.issues.front().message);
  const auto &workspace = *loaded.value;
  d::NativePackageSourceRequest compatibility;
  compatibility.name = "external-source";
  compatibility.targets.emplace("library::core", "core");
  compatibility.externalCmakeTargets.emplace("foundation::foundation", "Provider::Foundation");
  require(!d::project_native_package_sources(workspace, compatibility).valid(),
      "a CMake provider boundary must not bypass Registry source requirements");
  compatibility.compatibilityOnly = true;
  const auto externalSource = d::project_native_package_sources(workspace, compatibility);
  require(externalSource.valid() && externalSource.compatibilityOnly && externalSource.manifest.empty() &&
      externalSource.project.packages.empty() && externalSource.externalCmakeTargets.size() == 1 &&
      externalSource.owners.size() == 1 && externalSource.owners.contains(root / "library with spaces"),
      "explicit external compatibility must preserve source ownership without inventing a Registry provider or native publication");
  compatibility.externalCmakeTargets.emplace("absent::optional", "Provider::Optional");
  require(!d::project_native_package_sources(workspace, compatibility).valid(),
      "an unknown required external provider cannot disappear");
  compatibility.optionalExternalCmakeTargets.insert("absent::optional");
  const auto optionalSource = d::project_native_package_sources(workspace, compatibility);
  require(optionalSource.valid() && optionalSource.externalCmakeTargets.size() == 1,
      "an explicitly optional absent provider must not become a phantom dependency");
  d::NativePackageSourceRequest request;
  request.name = "source-package";
  request.targets.emplace("app", "app");
  const auto projected = d::project_native_package_sources(workspace, request);
  require(projected.valid(), projected.issues.empty() ? "projection failed" : projected.issues.front());
  require(projected.project.targets.size() == 3 && projected.project.members.empty() && projected.project.tests.empty(),
          "source export lost its closure or retained workspace/test composition");
  require(projected.owners.at(root).generic_u8string() == u8"sources" &&
      target(projected, "app").includes.front().paths.front() == "sources",
      "workspace-root export paths retained an empty trailing component");
  const auto roundtrip = p::parse_native_manifest_text(projected.manifest);
  require(roundtrip.valid(), "source export does not use the common native manifest contract");
  const auto &core = target(projected, workspace.targetIdentities.at("library::core"));
  require(core.cxxStandard == n::CxxStandard::cxx23 && core.outputName == "core" &&
              core.includes.front().paths.front() == "sources/library with spaces/include" &&
              core.sources.front() == "sources/library with spaces/src/core.cpp" &&
              core.platformRequirements.size() == 1 && !core.defaultBuild && core.systemRequirements.size() == 1 &&
              core.interproceduralOptimizationProfiles.release == false,
          "source export changed standards, paths, visibility, output identity or platform policy");
  require(!fs::exists(staged), "pure source projection wrote build contents");
  for (const auto &[owner, destination] : projected.owners)
  {
    // This fixture owns every file it copies. Production preparation must
    // additionally bind verified revisions, licenses and publication inputs.
    for (fs::recursive_directory_iterator file(owner), end; file != end; ++file)
    {
      if (file->is_directory())
      {
        if (projected.owners.contains(file->path()))
          file.disable_recursion_pending();
        continue;
      }
      require(file->is_regular_file(), "fixture has an unsupported source entry");
      const auto output = staged / destination / file->path().lexically_relative(owner);
      fs::create_directories(output.parent_path());
      fs::copy_file(file->path(), output);
    }
  }
  write(staged / "vix.toml", projected.manifest);
  e::NativeBuildRequest build;
  build.projectRoot = staged;
  build.target = "app";
  build.profile = "release";
  build.jobs = 1;
  build.compiler = VIX_ENGINE_TEST_COMPILER;
  build.cCompiler = VIX_ENGINE_TEST_C_COMPILER;
  const auto built = e::Engine{}.build(build);
  require(built.success(), "projected mixed C/C++ source package could not build: " + built.diagnostic);
  const auto artifact = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(),
                                     [](const auto &value) { return value.target == "app"; });
  require(artifact != built.plan.artifacts.end(), "projected application not published");
  e::process::Command command;
  const auto programPathBytes = artifact->path.generic_u8string();
  command.argv = {std::string{programPathBytes.begin(), programPathBytes.end()}};
  require(e::process::execute(command).success(), "projected application used the wrong dependency contents");
  const auto warm = e::Engine{}.build(build);
  require(warm.success() && warm.plan.tasks.empty(), "unchanged source package repeated build work");

  request.targets = {{"library::core", "core"}};
  request.externalTargets = {{"foundation::foundation", external("base")}};
  const auto separate = d::project_native_package_sources(workspace, request);
  require(separate.valid() && separate.project.targets.size() == 1 && separate.project.packages.size() == 1 &&
              separate.owners.size() == 1 && target(separate, "core").uses.empty() &&
              target(separate, "core").packageUses.size() == 1 &&
              target(separate, "core").packageUses.front().visibility == n::UsageVisibility::public_,
          "external package boundary was embedded, lost or given the wrong visibility");
  auto bad = request;
  bad.targets = {{"missing::target", "core"}};
  require(!d::project_native_package_sources(workspace, bad).valid(), "unknown source target was exported");
  bad = request;
  bad.externalTargets.emplace("library::core", external("duplicate"));
  require(!d::project_native_package_sources(workspace, bad).valid(), "exported target was also externalized");
  bad = request;
  bad.targets.emplace("app", "core");
  require(!d::project_native_package_sources(workspace, bad).valid(), "duplicate export target names were accepted");
  bad.targets = {{"app", "app"}};
  bad.externalTargets = {{"library::core", external("base")}, {"foundation::foundation", external("base", 2)}};
  const auto conflict = d::project_native_package_sources(workspace, bad);
  require(!conflict.valid() && conflict.issues.front().find("disagree on requirement") != std::string::npos,
          "conflicting external package versions were silently combined");
  auto unsupported = workspace;
  for (auto &entry : unsupported.targets)
    if (entry.localName == "core")
      entry.target.generatorUses.push_back("not-exported-generator");
  const auto rejected = d::project_native_package_sources(unsupported, request);
  require(!rejected.valid() && rejected.issues.front().find("owner-relative export") != std::string::npos,
          "unsupported generated-source closure was silently changed");
  require(d::project_native_package_sources(workspace, request).valid(),
          "unselected artifact availability declaration required an execution platform during source export");
  auto unavailable = request;
  unavailable.targets = {{"unselected", "unselected"}};
  const auto selectedAvailability = d::project_native_package_sources(workspace, unavailable);
  require(!selectedAvailability.valid() &&
              selectedAvailability.issues.front().find("owner-relative export") != std::string::npos,
          "selected artifact availability declaration was dropped from a source package");
  const auto contractFile = fixture.path / "contract with spaces.toml";
  write(contractFile, R"(format=1
[package]
source="registry"
registry="vix"
publisher="fixture"
name="source-package"
version="0.1.0"
[integration]
type="native-vix"
include-roots=["include"]
[[exports]]
name="core"
project-target="core"
)");
  const auto invoke = [&](const std::vector<std::string> &arguments)
  {
    e::process::Command invocation;
    invocation.argv = {VIX_PACKAGE_SOURCE_TOOL};
    invocation.argv.insert(invocation.argv.end(), arguments.begin(), arguments.end());
    invocation.mergeStdErr = false;
    e::process::ObservationOptions options;
    options.timeout = std::chrono::seconds{10};
    options.standardInput = std::string_view{};
    options.retainedBytes = 1024 * 1024;
    options.ownProcessGroup = true;
    options.retireDescendantsOnExit = true;
    return e::process::observe(invocation, options);
  };
  const auto utf8 = [](const fs::path &value)
  {
    const auto bytes = value.generic_u8string();
    return std::string{bytes.begin(), bytes.end()};
  };
  const auto inspected = invoke({utf8(root), utf8(contractFile), "--export", "library::core=core"});
  require(inspected.started && inspected.exitCode == 0 && !inspected.timedOut && !inspected.terminatingSignal &&
              inspected.captureComplete && inspected.evidenceComplete && inspected.inputComplete && inspected.stderrEvidence.empty(),
          "standalone source metadata tool failed: " + inspected.stderrEvidence);
  const auto metadata = nlohmann::json::parse(inspected.stdoutEvidence);
  require(metadata.at("format") == 1 && metadata.at("sources").size() == 2 && metadata.at("owners").size() == 2 &&
              metadata.at("manifest").get<std::string>().find(utf8(root)) == std::string::npos &&
              p::parse_package_contract_text(metadata.at("contract").get<std::string>()).valid(),
          "standalone source metadata tool lost its closure, leaked source paths or emitted an invalid contract");
  const auto help = invoke({"--help"});
  require(help.started && help.exitCode == 0 && help.stdoutEvidence.find("Usage:") != std::string::npos,
          "standalone source metadata tool help is unavailable");
  const auto compatible = invoke({"--cmake-workspace", utf8(root), "--name", "fixture_source", "--version", "1.2.3",
      "--export", "library::core=core", "--cmake-export", "core=fixture::core"});
  require(compatible.started && compatible.exitCode == 0 && compatible.stderrEvidence.empty(),
      "external compatibility metadata failed: " + compatible.stderrEvidence);
  const auto externalMetadata = nlohmann::json::parse(compatible.stdoutEvidence);
  require(externalMetadata.at("purpose") == "external-cmake" && !externalMetadata.contains("manifest") &&
      !externalMetadata.contains("contract") && externalMetadata.at("sources").size() == 2 &&
      externalMetadata.at("cmake").at("targets").get<std::string>().find("fixture::core") != std::string::npos,
      "external compatibility must retain native source ownership without inventing Registry requirements or a native manifest");
  const auto badVersion = invoke({"--cmake-workspace", utf8(root), "--name", "fixture_source", "--version", "1.2.3)message(FATAL_ERROR",
      "--export", "library::core=core", "--cmake-export", "core=fixture::core"});
  require(badVersion.exitCode != 0 && badVersion.stdoutEvidence.empty(), "malformed CMake version produced metadata");
  const auto malformed = invoke({utf8(root), utf8(contractFile), "--export", "="});
  require(malformed.started && malformed.exitCode != 0 &&
              malformed.stderrEvidence.find("invalid source package binding") != std::string::npos,
          "malformed source binding did not fail for its expected reason");
  const auto missing = invoke({utf8(root), utf8(contractFile), "--export", "missing::target=core"});
  require(missing.started && missing.exitCode != 0 &&
              missing.stderrEvidence.find("unknown target") != std::string::npos,
          "missing source target did not fail for its expected reason");
  std::cout << "Native source package projection: PASS\n";
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
