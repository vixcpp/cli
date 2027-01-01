#include <vix/cli/project/native/CanonicalHash.hpp>
#include <vix/cli/project/native/PackageBuildGraph.hpp>
#include <vix/cli/project/native/ProjectLockState.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/project/native/Validation.hpp>
#include <vix/engine/Process.hpp>
#include "DistributionTestDirectory.hpp"
#include <iostream>

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <stdexcept>

#ifndef VIX_PACKAGE_BUILD_CMAKE_COMMAND
#define VIX_PACKAGE_BUILD_CMAKE_COMMAND "cmake"
#endif

using namespace vix::cli::project::native;
namespace fs = std::filesystem;

namespace
{
  struct TempRoot
  {
    fs::path path{fs::temp_directory_path() / ("vix-p10r-build-" + std::to_string(
      std::chrono::steady_clock::now().time_since_epoch().count()))};
    ~TempRoot() { std::error_code error; fs::remove_all(path, error); }
  };

  void write(const fs::path &path, std::string_view bytes)
  {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    assert(output);
    output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    assert(output.good());
  }

  std::string read(const fs::path &path)
  {
    std::ifstream input(path, std::ios::binary);
    assert(input);
    return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
  }

  std::string quote(const fs::path &path) { return "\"" + path.string() + "\""; }

  Lockfile make_lock(const NativeProject &project, RegistryLockNode a, RegistryLockNode b)
  {
    Lockfile lock;
    const auto bId = b.id;
    a.dependencies.push_back({"b", bId});
    const auto rootRequirement = std::get<RegistryRequirement>(project.packages.front().source);
    const NormalizedDeclaredRegistry declared{rootRequirement.identity, rootRequirement.version};
    lock.roots.push_back({"a", declared, a.id});
    const NormalizedDeclaredRegistry directB{b.identity, ExactVersion{b.version}};
    lock.roots.push_back({"b", directB, b.id});
    lock.rootRequirementsDigest = project_requirements_digest(project);
    lock.nodes.emplace_back(std::move(a));
    lock.nodes.emplace_back(std::move(b));
    return lock;
  }

  void write_package(const fs::path &root, std::string_view name, std::string_view source,
    std::string_view header, std::string_view extraContract = {})
  {
    write(root / "vix.package.toml", std::string{
      "format = 1\n[package]\nsource = \"registry\"\nregistry = \"vix\"\npublisher = \"test\"\nname = \""} +
      std::string{name} + "\"\nversion = \"1.0.0\"\n" + std::string{extraContract} +
      "[integration]\ntype = \"native-vix\"\ninclude-roots = [\"include\"]\n" +
      "[[exports]]\nname = \"core\"\nproject-target = \"" + std::string{name} + "_core\"\n");
    write(root / "include" / (std::string{name} + ".hpp"), header);
    write(root / "src" / (std::string{name} + ".cpp"), source);
    write(root / "vix.toml", std::string{
      "format = 1\n[project]\nname = \""} + std::string{name} + "\"\n[[targets]]\nname = \"" +
      std::string{name} + "_core\"\nkind = \"static\"\nsources = [\"src/" +
      std::string{name} + ".cpp\"]\n[targets.includes]\npublic = [\"include\"]\n");
  }

  void integration_and_failure_tests()
  {
    TempRoot temp;
    const auto projectRoot = temp.path / "app";
    const auto packageA = temp.path / "packages" / "a";
    const auto packageB = temp.path / "packages" / "b";
    write(projectRoot / "main.cpp", "#include <a.hpp>\nint main() { return a_answer() == 43 ? 0 : 1; }\n");
    write_package(packageB, "b", "#include <b.hpp>\nint b_answer() { return 42; }\n",
      "#pragma once\nint b_answer();\n");
    write_package(packageA, "a", "#include <a.hpp>\nint a_answer() { return b_answer() + 1; }\n",
      "#pragma once\n#include <b.hpp>\nint a_answer();\n",
      "[[packages]]\nalias = \"b\"\nsource = \"registry\"\nregistry = \"vix\"\npublisher = \"test\"\nname = \"b\"\nrequirement = { exact = \"1.0.0\" }\n");

    write(packageA / "vix.toml", "format = 1\n[project]\nname = \"a\"\n[[packages]]\nalias = \"b\"\nsource = \"registry\"\nregistry = \"vix\"\npublisher = \"test\"\nname = \"b\"\nrequirement = { exact = \"1.0.0\" }\n[[targets]]\nname = \"a_core\"\nkind = \"static\"\nsources = [\"src/a.cpp\"]\n[targets.includes]\npublic = [\"include\"]\n[[targets.package-uses]]\npackage = \"b\"\ntarget = \"core\"\nvisibility = \"public\"\n");
    write(packageA / "src/a.cpp", "#include <a.hpp>\nint a_answer() { return b_answer() + 1; }\n");

    const auto appManifest = parse_native_manifest_text(
      "format = 1\n[project]\nname = \"consumer\"\n[[packages]]\nalias = \"a\"\nsource = \"registry\"\nregistry = \"vix\"\npublisher = \"test\"\nname = \"a\"\nrequirement = { exact = \"1.0.0\" }\n[[packages]]\nalias = \"b\"\nsource = \"registry\"\nregistry = \"vix\"\npublisher = \"test\"\nname = \"b\"\nrequirement = { exact = \"1.0.0\" }\n[[targets]]\nname = \"app\"\nkind = \"executable\"\nsources = [\"main.cpp\"]\n[[targets.package-uses]]\npackage = \"a\"\ntarget = \"core\"\nvisibility = \"private\"\n[[targets.package-uses]]\npackage = \"b\"\ntarget = \"core\"\nvisibility = \"private\"\n");
    assert(appManifest.valid());
    const RegistryPackageIdentity identityA{"vix", "test", "a"};
    const RegistryPackageIdentity identityB{"vix", "test", "b"};
    const Version version{1, 0, 0, std::nullopt};
    RegistryLockNode a; a.identity = identityA; a.version = version;
    a.id = registry_node_id({identityA, version});
    a.contentDigest = "sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    RegistryLockNode b; b.identity = identityB; b.version = version;
    b.id = registry_node_id({identityB, version});
    b.contentDigest = "sha256:bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    auto lock = make_lock(*appManifest.value, a, b);

    const std::vector<MaterializedLockedPackage> materialized{
      {a.id, *PackageContentId::parse(a.contentDigest), packageA},
      {b.id, *PackageContentId::parse(b.contentDigest), packageB}};
    const auto neutral = resolve_package_build_graph(*appManifest.value,
        projectRoot, lock, materialized);
    assert(neutral.valid() && !neutral.cmakeLists);
    auto unresolvedProjection = neutral;
    unresolvedProjection.resolvedTargets.front().target.localUses = {{UsageVisibility::private_, "child", "config"}};
    const auto unprojected = generate_package_build_graph(*appManifest.value, unresolvedProjection, vix::engine::SanitizerMode::None);
    assert(!unprojected.valid() && !unprojected.cmakeLists &&
        unprojected.issues.front().message.find("unresolved local target uses") != std::string::npos);
    auto artifactTestProject = *appManifest.value;
    artifactTestProject.format = 2;
    artifactTestProject.tests = {{"consume", "app"}};
    artifactTestProject.tests.front().artifactArguments = {{0, "app"}};
    const auto rejectedTestProjection = generate_package_build_graph(artifactTestProject, neutral, vix::engine::SanitizerMode::None);
    assert(!rejectedTestProjection.valid() && !rejectedTestProjection.cmakeLists &&
        rejectedTestProjection.issues.front().message.find("test artifact arguments") != std::string::npos);
    auto pathProjection = neutral;
    pathProjection.resolvedTargets.front().target.pathDefinitions = {{UsageVisibility::private_, "SOURCE_PATH", "", ".", ""}};
    const auto rejectedPathProjection = generate_package_build_graph(*appManifest.value, pathProjection, vix::engine::SanitizerMode::None);
    assert(!rejectedPathProjection.valid() && !rejectedPathProjection.cmakeLists &&
        rejectedPathProjection.issues.front().message.find("path-valued compilation definitions") != std::string::npos);
    const auto originalB = read(packageB / "vix.toml");
    auto workspacePackage = originalB;
    workspacePackage.replace(0, std::string{"format = 1"}.size(), "format = 2");
    for (const auto *declaration : {
        "\n[[workspace.members]]\nname=\"child\"\npath=\"child\"\n",
        "\n[[targets.local-uses]]\nmember=\"child\"\ntarget=\"config\"\nvisibility=\"public\"\n"})
    {
      write(packageB / "vix.toml", workspacePackage + declaration);
      const auto unresolved = resolve_package_build_graph(*appManifest.value, projectRoot, lock, materialized);
      assert(!unresolved.valid() && std::any_of(unresolved.issues.begin(), unresolved.issues.end(), [](const auto &item) {
        return item.code == PackageBuildGraphIssueCode::invalid_native_package && item.message.find("workspace-aware") != std::string::npos;
      }));
    }
    auto pathPackage = originalB;
    pathPackage.replace(0, std::string{"format = 1"}.size(), "format = 2");
    pathPackage += "\n[[targets.path-definitions]]\nname='FIXTURE_PATH'\ntarget='fixture'\nvisibility='public'\n"
        "[[targets]]\nname='fixture'\nkind='static'\nsources=['src/b.cpp']\ndefault-build=false\n";
    write(packageB / "vix.toml", pathPackage);
    const auto boundPackage = resolve_package_build_graph(*appManifest.value, projectRoot, lock, materialized);
    assert(boundPackage.valid());
    const auto owner = std::find_if(boundPackage.resolvedTargets.begin(), boundPackage.resolvedTargets.end(), [&](const auto &entry) {
      return entry.packageNodeId == b.id && entry.localName == "b_core";
    });
    const auto fixture = std::find_if(boundPackage.resolvedTargets.begin(), boundPackage.resolvedTargets.end(), [&](const auto &entry) {
      return entry.packageNodeId == b.id && entry.localName == "fixture";
    });
    assert(owner != boundPackage.resolvedTargets.end() && fixture != boundPackage.resolvedTargets.end());
    assert(owner->target.pathDefinitions.front().target == "fixture" &&
        owner->resolvedArtifactTargets == std::vector<std::string>{fixture->buildName});
    write(packageB / "vix.toml", originalB);
    const auto graph = generate_package_build_graph(*appManifest.value, projectRoot, lock, materialized);
    assert(graph.valid() && graph.cmakeLists);
    const auto projected = generate_package_build_graph(*appManifest.value, neutral,
        vix::engine::SanitizerMode::None);
    assert(projected.valid() && projected.cmakeLists == graph.cmakeLists);
    assert(neutral.resolvedTargets.size() == graph.resolvedTargets.size());
    assert(graph.cmakeLists->find((projectRoot / "main.cpp").generic_string()) != std::string::npos);
    assert(graph.cmakeLists->find((packageB / "include").generic_string()) != std::string::npos);
    assert(graph.cmakeLists->find("set(CMAKE_EXPORT_COMPILE_COMMANDS ON)") != std::string::npos);
    const auto scoped = [](const std::string &id, const std::string &name)
    { return "vix_pkg_" + sha256_hex("VIX-PACKAGE-TARGET-v1\n" + id + "\n" + name); };
    const auto aTarget = scoped(a.id, "a_core"), bTarget = scoped(b.id, "b_core");
    const auto resolved = [&](const std::string &buildName)
    {
      return std::find_if(graph.resolvedTargets.begin(), graph.resolvedTargets.end(),
          [&](const auto &target) { return target.buildName == buildName; });
    };
    const auto app = resolved("app"), aCore = resolved(aTarget), bCore = resolved(bTarget);
    assert(app != graph.resolvedTargets.end() && aCore != graph.resolvedTargets.end() &&
           bCore != graph.resolvedTargets.end());
    assert(aCore->packageNodeId == a.id && bCore->packageNodeId == b.id);
    assert(std::any_of(app->resolvedUses.begin(), app->resolvedUses.end(),
        [&](const auto &use) { return use.target == aTarget; }));
    assert(std::any_of(aCore->resolvedUses.begin(), aCore->resolvedUses.end(),
        [&](const auto &use) { return use.target == bTarget; }));
    assert(graph.cmakeLists->find("add_library(" + aTarget + " STATIC") != std::string::npos);
    assert(graph.cmakeLists->find("target_include_directories(" + bTarget) != std::string::npos);
    assert(graph.cmakeLists->find("target_link_libraries(app PRIVATE " + aTarget + ")") !=
           std::string::npos);
    assert(graph.cmakeLists->find("target_link_libraries(app PRIVATE " + bTarget + ")") !=
           std::string::npos);
    assert(graph.cmakeLists->find("target_link_libraries(" + aTarget + " PUBLIC " + bTarget +
                                  ")") != std::string::npos);
    assert(graph.cmakeLists->find(
        "target_compile_options(app PRIVATE -Wall -Wextra -Wno-unused-parameter "
        "-Woverloaded-virtual -Wformat-security -Wimplicit-fallthrough)") != std::string::npos);
    assert(graph.cmakeLists->find("target_compile_options(" + aTarget +
                                  " PRIVATE -Wall -Wextra") != std::string::npos);
    assert(graph.cmakeLists->find("target_compile_options(app PRIVATE /W4 /wd4100)") !=
           std::string::npos);
    auto sdkProject = *appManifest.value;
    sdkProject.targets.front().sdkRequirements = {
        {UsageVisibility::private_, "Files"},
        {UsageVisibility::private_, "Network"}};
    auto sdkLock = lock;
    sdkLock.rootRequirementsDigest = project_requirements_digest(sdkProject);
    const auto sdkGraph = generate_package_build_graph(sdkProject, projectRoot,
                                                        sdkLock, materialized);
    assert(sdkGraph.valid() && sdkGraph.cmakeLists);
    assert(sdkGraph.cmakeLists->find("find_package(Vix CONFIG REQUIRED COMPONENTS Files Network)") != std::string::npos);
    assert(sdkGraph.cmakeLists->find("target_link_libraries(app PRIVATE vix::vix_files)") != std::string::npos);
    assert(sdkGraph.cmakeLists->find("target_link_libraries(app PRIVATE vix::vix_network)") != std::string::npos);
    auto registeredTestProject = *appManifest.value;
    registeredTestProject.tests.push_back({"app-smoke", "app"});
    const auto testGraph = generate_package_build_graph(registeredTestProject, projectRoot, lock, materialized);
    assert(testGraph.valid() && testGraph.cmakeLists);
    assert(testGraph.cmakeLists->find("enable_testing()") != std::string::npos);
    assert(testGraph.cmakeLists->find("add_test(NAME [[app-smoke]] COMMAND $<TARGET_FILE:app>)") != std::string::npos);
    const auto repeated = generate_package_build_graph(*appManifest.value, projectRoot, lock, materialized);
    assert(repeated.valid() && repeated.cmakeLists == graph.cmakeLists);

    const std::pair<vix::engine::SanitizerMode, std::string_view> diagnosticModes[] = {
      {vix::engine::SanitizerMode::AddressUndefined, "address,undefined"},
      {vix::engine::SanitizerMode::Address, "address"},
      {vix::engine::SanitizerMode::Undefined, "undefined"},
      {vix::engine::SanitizerMode::Thread, "thread"}};
    for (const auto &[mode, instrumentation] : diagnosticModes)
    {
      const auto instrumented = generate_package_build_graph(
        *appManifest.value, projectRoot, lock, materialized, mode);
      assert(instrumented.valid() && instrumented.cmakeLists);
      const std::string flag = "-fsanitize=" + std::string{instrumentation};
      assert(instrumented.cmakeLists->find(flag) != std::string::npos);
      assert(instrumented.cmakeLists->find("target_link_options(app PRIVATE " + flag + ")") != std::string::npos);
      if (mode == vix::engine::SanitizerMode::AddressUndefined ||
          mode == vix::engine::SanitizerMode::Undefined)
        assert(instrumented.cmakeLists->find("-fno-sanitize-recover=all") != std::string::npos);
    }

    auto missing = generate_package_build_graph(*appManifest.value, projectRoot, lock,
      {{a.id, *PackageContentId::parse(a.contentDigest), packageA}});
    assert(!missing.valid() && missing.issues.front().code == PackageBuildGraphIssueCode::missing_materialization);
    const auto emptyPackageRoot = temp.path / "empty-package";
    fs::create_directories(emptyPackageRoot);
    auto missingContract = generate_package_build_graph(*appManifest.value, projectRoot, lock,
      {{a.id, *PackageContentId::parse(a.contentDigest), packageA},
       {b.id, *PackageContentId::parse(b.contentDigest), emptyPackageRoot}});
    assert(!missingContract.valid() && missingContract.issues.front().code == PackageBuildGraphIssueCode::missing_package_metadata);
    auto badUseProject = *appManifest.value;
    badUseProject.targets.front().packageUses.front().exportName = "absent";
    auto missingExport = generate_package_build_graph(badUseProject, projectRoot, lock, materialized);
    assert(!missingExport.valid());
    auto collidingProject = *appManifest.value;
    collidingProject.targets.front().name = "a_core";
    const auto collision = generate_package_build_graph(collidingProject, projectRoot, lock, materialized);
    assert(collision.valid()); // Root/package local names are separate namespaces.

    auto invalidRoot = *appManifest.value;
    invalidRoot.name.clear();
    invalidRoot.targets.front().definitions.push_back({UsageVisibility::private_, {"-DINVALID"}});
    const auto constraints = validate_native_project(invalidRoot);
    assert(!constraints.valid() && constraints.issues.size() >= 2);
    const auto rejectedRoot = resolve_package_build_graph(invalidRoot, projectRoot, lock, materialized);
    assert(!rejectedRoot.valid() && rejectedRoot.issues.size() == constraints.issues.size());
    for (std::size_t index = 0; index < constraints.issues.size(); ++index)
    {
      assert(rejectedRoot.issues[index].code == PackageBuildGraphIssueCode::invalid_project);
      assert(rejectedRoot.issues[index].subject == constraints.issues[index].subject);
      assert(rejectedRoot.issues[index].message == constraints.issues[index].message);
    }

    NativeTarget importedTarget;
    importedTarget.name = "missing-import";
    importedTarget.kind = TargetKind::static_library;
    importedTarget.artifact = "missing.a";
    auto missingImportedProject = *appManifest.value;
    missingImportedProject.format = 2;
    missingImportedProject.targets.push_back(importedTarget);
    const auto missingImportedGraph = resolve_package_build_graph(missingImportedProject,
        projectRoot, lock, materialized);
    assert(!missingImportedGraph.valid());
    assert(missingImportedGraph.issues.front().code == PackageBuildGraphIssueCode::invalid_project);
    assert(missingImportedGraph.issues.front().subject == "missing-import.artifact");
    assert(missingImportedGraph.issues.front().message.find("imported artifact file does not exist") != std::string::npos);
    const auto deferred = resolve_package_build_graph(missingImportedProject, projectRoot, lock, materialized,
        RootImportAvailability::deferred_to_native_plan);
    assert(deferred.valid());
    const auto invalidPolicy = resolve_package_build_graph(missingImportedProject, projectRoot, lock, materialized,
        static_cast<RootImportAvailability>(999));
    assert(!invalidPolicy.valid() && invalidPolicy.issues.front().message.find("unknown root import availability policy") != std::string::npos);
    auto strictPackageText = read(packageB / "vix.toml");
    auto optionalPackageText = strictPackageText;
    optionalPackageText.replace(optionalPackageText.find("format = 1"), 10, "format = 2");
    write(packageB / "vix.toml", optionalPackageText + "\n[[targets]]\nname=\"missing-package-import\"\nkind=\"static\"\nartifact=\"missing-package.a\"\n");
    const auto incompletePackage = resolve_package_build_graph(*appManifest.value, projectRoot, lock, materialized,
        RootImportAvailability::deferred_to_native_plan);
    assert(!incompletePackage.valid() && std::any_of(incompletePackage.issues.begin(), incompletePackage.issues.end(), [](const auto &entry) {
      return entry.code == PackageBuildGraphIssueCode::invalid_native_package && entry.message.find("imported artifact file does not exist") != std::string::npos;
    }));
    write(packageB / "vix.toml", strictPackageText);
    missingImportedProject.format = 1;
    const auto invalidImportedModel = validate_native_project(missingImportedProject);
    assert(!invalidImportedModel.valid());
    assert(std::any_of(invalidImportedModel.issues.begin(), invalidImportedModel.issues.end(),
      [](const auto &constraint) { return constraint.code == ValidationCode::invalid_imported_target; }));
    assert(to_string(ValidationCode::invalid_imported_target) == "invalid_imported_target");

    auto importedProjection = graph;
    importedProjection.resolvedTargets.front().target.artifact = "prebuilt.a";
    const auto unsupportedImport = generate_package_build_graph(*appManifest.value, std::move(importedProjection), vix::engine::SanitizerMode::None);
    assert(!unsupportedImport.valid() && !unsupportedImport.cmakeLists);
    assert(unsupportedImport.issues.front().message.find("require the native Engine backend") != std::string::npos);

    const auto validNativeContract = read(packageB / "vix.package.toml");
    auto invalidTargetContract = validNativeContract;
    invalidTargetContract.replace(invalidTargetContract.find("project-target = \"b_core\""),
      std::string{"project-target = \"b_core\""}.size(), "project-target = \"missing\"");
    write(packageB / "vix.package.toml", invalidTargetContract);
    const auto invalidTarget = generate_package_build_graph(*appManifest.value,
      projectRoot, lock, materialized);
    assert(!invalidTarget.valid() &&
      invalidTarget.issues.front().code == PackageBuildGraphIssueCode::invalid_native_package &&
      invalidTarget.issues.front().message.find("unknown native project target: missing") != std::string::npos);
    write(packageB / "vix.package.toml", validNativeContract);

    write(packageB / "vix.package.toml", "format = 1\n[package]\nsource = \"registry\"\nregistry = \"vix\"\npublisher = \"test\"\nname = \"b\"\nversion = \"1.0.0\"\n[integration]\ntype = \"cmake-config\"\nconfig-name = \"BConfig\"\n[[exports]]\nname = \"core\"\ncmake-target = \"B::b\"\n");
    const auto cmakeConfigGraph = generate_package_build_graph(*appManifest.value, projectRoot, lock, materialized);
    assert(cmakeConfigGraph.valid() && cmakeConfigGraph.cmakeLists);
    assert(cmakeConfigGraph.cmakeLists->find("list(PREPEND CMAKE_PREFIX_PATH [[" +
        packageB.generic_string() + "]])") != std::string::npos);
    assert(cmakeConfigGraph.cmakeLists->find("find_package(BConfig CONFIG REQUIRED PATHS [[" +
                                             packageB.generic_string() + "]] NO_DEFAULT_PATH)") !=
           std::string::npos);
    assert(cmakeConfigGraph.cmakeLists->find("if(NOT TARGET B::b)") != std::string::npos);
    write(packageB / "vix.package.toml", "format = 2\n");
    const auto invalidContract = generate_package_build_graph(*appManifest.value, projectRoot, lock, materialized);
    assert(!invalidContract.valid() && invalidContract.issues.front().code == PackageBuildGraphIssueCode::invalid_package_contract);

    // Exercise the emitted graph with a real CMake configure/build/run.
    const auto generatedSource = temp.path / "generated";
    const auto buildRoot = temp.path / "build";
    write(generatedSource / "CMakeLists.txt", *graph.cmakeLists +
      "file(GENERATE OUTPUT \"${CMAKE_BINARY_DIR}/vix-test-app-path-$<CONFIG>.txt\" CONTENT \"$<TARGET_FILE:app>\")\n"
      "file(GENERATE OUTPUT \"${CMAKE_BINARY_DIR}/vix-test-app-includes-$<CONFIG>.txt\" CONTENT \"$<JOIN:$<TARGET_PROPERTY:app,INCLUDE_DIRECTORIES>,\\n>\")\n");
    const auto configure = std::string{"\""} + VIX_PACKAGE_BUILD_CMAKE_COMMAND + "\" -S " +
      quote(generatedSource) + " -B " + quote(buildRoot) + " -DCMAKE_BUILD_TYPE=Release";
    assert(std::system(configure.c_str()) == 0);
    const auto build = std::string{"\""} + VIX_PACKAGE_BUILD_CMAKE_COMMAND + "\" --build " + quote(buildRoot) + " --config Release";
    assert(std::system(build.c_str()) == 0);
    const auto includes = read(buildRoot / "vix-test-app-includes-Release.txt");
    assert(includes.find((packageB / "include").generic_string()) != std::string::npos);
    assert(includes.find((packageA / "include").generic_string()) != std::string::npos);
    if (fs::exists(buildRoot / "compile_commands.json"))
    {
      const auto compileCommands = read(buildRoot / "compile_commands.json");
      assert(compileCommands.find((packageB / "include").generic_string()) != std::string::npos);
      assert(compileCommands.find((packageA / "include").generic_string()) != std::string::npos);
    }
    const auto executable = fs::path{read(buildRoot / "vix-test-app-path-Release.txt")};
    assert(!executable.empty() && std::system(quote(executable).c_str()) == 0);
  }

  void native_feature_projects_and_exports()
  {
    TempRoot temporary;
    const auto root = temporary.path / "features";
    write_package(root, "feature", "int feature_value(){return 0;}\n", "#pragma once\n");
    auto packageProject = parse_native_manifest_file(root / "vix.toml");
    const auto contract = parse_package_contract_file(root / "vix.package.toml");
    assert(packageProject.valid() && contract.valid());
    packageProject.value->format = 2;
    packageProject.value->features = {{"extra", {}, {}}};
    packageProject.value->targets.front().requiresFeatures = {"extra"};
    const auto disabledExport = validate_native_package(*packageProject.value, *contract.value, root);
    assert(!disabledExport.valid());
    assert(std::any_of(disabledExport.issues.begin(), disabledExport.issues.end(), [](const auto &issue) {
      return issue.code == ValidationCode::invalid_export_mapping;
    }));
    packageProject.value->enabledFeatures = {"extra"};
    assert(validate_native_package(*packageProject.value, *contract.value, root).valid());
    packageProject.value->members = {{"child", "child"}};
    const auto unresolvedMembers = validate_native_package(*packageProject.value, *contract.value, root);
    assert(!unresolvedMembers.valid() && std::any_of(unresolvedMembers.issues.begin(), unresolvedMembers.issues.end(), [](const auto &item) {
      return item.code == ValidationCode::invalid_workspace_member && item.message.find("workspace-aware") != std::string::npos;
    }));
    packageProject.value->members.clear();
    packageProject.value->targets.front().localUses = {{UsageVisibility::public_, "child", "config"}};
    const auto unresolvedLocal = validate_native_package(*packageProject.value, *contract.value, root);
    assert(!unresolvedLocal.valid() && std::any_of(unresolvedLocal.issues.begin(), unresolvedLocal.issues.end(), [](const auto &item) {
      return item.code == ValidationCode::invalid_local_use && item.message.find("workspace-aware") != std::string::npos;
    }));
    packageProject.value->targets.front().localUses.front().requiresFeatures = {"extra"};
    packageProject.value->enabledFeatures.clear();
    packageProject.value->targets.front().requiresFeatures.clear();
    assert(validate_native_package(*packageProject.value, *contract.value, root).valid());

    NativeProject project; project.format = 2; project.name = "optional-graph";
    project.features = {{"extra", {}, {}}};
    NativeTarget optional; optional.name = "optional"; optional.kind = TargetKind::static_library;
    optional.sources = {"missing-optional.cpp"}; optional.requiresFeatures = {"extra"};
    NativeTarget app; app.name = "app"; app.sources = {"main.cpp"};
    app.featureUses = {{UsageVisibility::private_, "optional", {"extra"}}};
    NativeTarget disabled; disabled.name = "disabled"; disabled.sources = {"missing-disabled.cpp"};
    disabled.requiresFeatures = {"extra"};
    project.targets = {app, optional, disabled}; project.tests = {{"consumer", "app"}, {"disabled", "disabled"}};
    write(root / "main.cpp", "int main(){return 0;}\n");
    Lockfile lock; lock.rootRequirementsDigest = project_requirements_digest(project);
    const auto off = resolve_package_build_graph(project, root, lock, {});
    assert(off.valid() && off.resolvedTargets.size() == 1 && off.resolvedTargets.front().buildName == "app");
    const auto bridge = generate_package_build_graph(project, off, vix::engine::SanitizerMode::None);
    assert(bridge.valid() && bridge.cmakeLists && bridge.cmakeLists->find("missing-optional") == std::string::npos &&
        bridge.cmakeLists->find("missing-disabled") == std::string::npos);
    write(root / "missing-optional.cpp", "int optional_value(){return 0;}\n");
    write(root / "missing-disabled.cpp", "int main(){return 0;}\n");
    project.enabledFeatures = {"extra"};
    const auto on = resolve_package_build_graph(project, root, lock, {});
    assert(on.valid() && on.resolvedTargets.size() == 3);
    const auto consumer = std::find_if(on.resolvedTargets.begin(), on.resolvedTargets.end(), [](const auto &entry) { return entry.buildName == "app"; });
    assert(consumer != on.resolvedTargets.end() && consumer->resolvedUses.size() == 1 && consumer->resolvedUses.front().target == "optional");
    project.members = {{"child", "child"}};
    const auto members = resolve_package_build_graph(project, root, lock, {});
    assert(!members.valid() && members.issues.front().code == PackageBuildGraphIssueCode::invalid_project &&
        members.issues.front().message.find("workspace-aware") != std::string::npos);
    project.members.clear();
    project.targets.front().localUses = {{UsageVisibility::private_, "child", "config"}};
    const auto local = resolve_package_build_graph(project, root, lock, {});
    assert(!local.valid() && local.issues.front().code == PackageBuildGraphIssueCode::invalid_project &&
        local.issues.front().message.find("workspace-aware") != std::string::npos);
  }

  void unsupported_cmake_projection_fails_explicitly()
  {
    TempRoot temporary;
    const auto root = temporary.path / "bridge-capabilities";
    write(root / "main.cpp", "int main(){return 0;}\n");
    write(root / "main.c", "int main(void){return 0;}\n");
    write(root / "extra.cpp", "int extra(){return 41;}\n");
    write(root / "config.in", "#define VALUE @VALUE@\n");
    NativeProject project; project.format = 2; project.name = "bridge-capabilities";
    NativeTarget app; app.name = "app"; app.sources = {"main.cpp"}; project.targets = {app};
    Lockfile lock; lock.rootRequirementsDigest = project_requirements_digest(project);
    const auto rejected = [&](NativeProject value, std::string_view reason) {
      const auto graph = resolve_package_build_graph(value, root, lock, {});
      assert(graph.valid()); // This is a supported native model, not bad TOML.
      const auto projection = generate_package_build_graph(value, graph, vix::engine::SanitizerMode::None);
      assert(!projection.valid() && !projection.cmakeLists && std::any_of(projection.issues.begin(), projection.issues.end(), [&](const auto &item) {
        return item.code == PackageBuildGraphIssueCode::invalid_project && item.message.find(reason) != std::string::npos &&
            item.message.find("native Engine") != std::string::npos;
      }));
    };
    auto negative = project;
    negative.targets.front().defaultBuild = false;
    negative.tests = {{"negative", "app"}};
    negative.tests.front().kind = NativeTestKind::compile_fail;
    negative.tests.front().expectedDiagnostic = "required source error";
    rejected(negative, "compile-fail");
    negative.tests.front().kind = NativeTestKind::compile_pass;
    negative.tests.front().expectedDiagnostic.clear();
    rejected(negative, "compile-pass");
    auto conditional = project;
    conditional.targets.front().sourceGroups = {{{"extra.cpp"}, {NativeOperatingSystem::linux_}, {}}};
    rejected(conditional, "source groups");
    conditional = project;
    vix::engine::native::NativePlatformRequirements platformRequirements;
    platformRequirements.operatingSystems = {NativeOperatingSystem::linux_};
    platformRequirements.definitions = {{UsageVisibility::private_, {"LOCAL_PLATFORM=1"}}};
    conditional.targets.front().platformRequirements = {platformRequirements};
    rejected(conditional, "platform usage requirements");
    auto configured = project;
    configured.targets.front().configuredHeaders = {{UsageVisibility::private_, "config.in", "config.hpp", {{"VALUE", "41"}}}};
    rejected(configured, "configured headers");
    configured = project;
    configured.targets.front().configuredSources = {{"config.in", "generated.cpp", {{"VALUE", "41"}}}};
    rejected(configured, "configured sources");
    auto ipo = project;
    ipo.targets.front().interproceduralOptimization = true;
    rejected(ipo, "interprocedural optimization");
    ipo.targets.front().interproceduralOptimization.reset();
    ipo.targets.front().interproceduralOptimizationProfiles = {false, true};
    rejected(ipo, "interprocedural optimization");
    auto policy = project;
    NativeCompileOptions options; options.exceptions = false;
    policy.targets.front().compileRequirements = {{UsageVisibility::private_, options}};
    rejected(policy, "compilation requirements");
    auto explicitLanguage = project; explicitLanguage.targets.front().language = NativeLanguage::cxx;
    rejected(explicitLanguage, "compilation language");
    auto cMinimum = project; cMinimum.cStandard = CStandard::c11;
    rejected(cMinimum, "C standard");
    auto cSource = project; cSource.targets.front().sources = {"main.c"};
    rejected(cSource, "C sources");
    auto selected = project; selected.targets.front().defaultBuild = false;
    rejected(selected, "default-build");
    auto naming = project;
    naming.targets.front().kind = TargetKind::shared_library;
    naming.targets.front().outputName = "public-api"; naming.targets.front().libraryPrefix = "";
    naming.targets.front().sharedVersion = vix::engine::native::NativeSharedVersion{"1.2.3", "1"};
    const auto namedProjection = generate_package_build_graph(naming, root, lock, {});
    assert(namedProjection.valid() && namedProjection.cmakeLists);
    assert(namedProjection.cmakeLists->find("PROPERTIES OUTPUT_NAME") != std::string::npos);
    assert(namedProjection.cmakeLists->find("PROPERTIES PREFIX") != std::string::npos);
    assert(namedProjection.cmakeLists->find("PROPERTIES VERSION") != std::string::npos && namedProjection.cmakeLists->find("SOVERSION") != std::string::npos);
    const auto compatible = generate_package_build_graph(project, root, lock, {});
    assert(compatible.valid() && compatible.cmakeLists);
  }

  void literal_test_registration_bridge(const fs::path &testRunner)
  {
    TempRoot temporary;
    const auto root = temporary.path / "literal-tests";
    fs::create_directories(root);
    fs::copy_file(VIX_PACKAGE_BUILD_TEST_ARGUMENTS_SOURCE, root / "main.cpp");
    NativeProject project;
    project.format = 2; project.name = "literal-tests";
    NativeTarget app;
    app.name = "app"; app.sources = {"main.cpp"};
    app.systemRequirements = {{UsageVisibility::private_, SystemRequirementKind::threads},
        {UsageVisibility::private_, SystemRequirementKind::math}};
    project.targets = {app};
    const auto marker = temporary.path / "observation";
    project.tests = {{"literal", "app", {"with space", "", "$<CONFIG>;literal", "\nleading", "quote\"backslash\\]]", "${VIX_TEST_PROGRAM}", "\\${VIX_TEST_PROGRAM}"},
        {{"VIX_TEST_VALUE", "\n; $<CONFIG> [[ ]] \" \\ ${VIX_TEST_PROGRAM}"}, {"VIX_TEST_EMPTY", ""}, {"VIX_TEST_MARKER", marker.string()}}}};
    Lockfile lock;
    lock.rootRequirementsDigest = project_requirements_digest(project);
    const auto graph = generate_package_build_graph(project, root, lock, {});
    assert(graph.valid() && graph.cmakeLists);
    assert(graph.cmakeLists->find("find_package(Threads REQUIRED)") != std::string::npos);
    assert(graph.cmakeLists->find("target_link_libraries(app PRIVATE Threads::Threads)") != std::string::npos);
    assert(graph.cmakeLists->find("if (UNIX)\n  target_link_libraries(app PRIVATE m)\nendif()") != std::string::npos);
    auto frameworkProject = project;
    frameworkProject.targets.front().systemRequirements.push_back({UsageVisibility::private_, SystemRequirementKind::apple_framework, "Foundation"});
    const auto frameworkGraph = generate_package_build_graph(frameworkProject, root, lock, {});
    assert(frameworkGraph.valid() && frameworkGraph.cmakeLists &&
        frameworkGraph.cmakeLists->find("target_link_libraries(app PRIVATE [[-framework Foundation]])") != std::string::npos &&
        frameworkGraph.cmakeLists->find("A framework system capability requires a macOS target") != std::string::npos);
    write(root / "CMakeLists.txt", *graph.cmakeLists);
    const auto build = temporary.path / "build";
    const auto run = [&](std::vector<std::string> arguments) {
      vix::engine::process::Command command;
      command.argv = std::move(arguments);
      const auto result = vix::engine::process::execute(command);
      if (!result.success()) std::cerr << result.errorMessage << '\n' << result.output;
      assert(result.success());
    };
    run({VIX_PACKAGE_BUILD_CMAKE_COMMAND, "-S", root.string(), "-B", build.string()});
    run({VIX_PACKAGE_BUILD_CMAKE_COMMAND, "--build", build.string(), "--config", "Release"});
    run({VIX_PACKAGE_BUILD_CTEST_COMMAND, "--test-dir", build.string(), "-C", "Release", "--output-on-failure"});
    assert(read(marker) == "observed all test arguments and environment\n");
    project.tests.front().expectedExitCode = 17;
    project.tests.front().environment.emplace_back("VIX_TEST_EXIT", "17");
    project.tests.front().timeout = std::chrono::seconds{5};
    const auto generate = [&] {
      const auto emitted = generate_package_build_graph(project, root, lock, {});
      assert(emitted.valid() && emitted.cmakeLists);
      write(root / "CMakeLists.txt", *emitted.cmakeLists);
      run({VIX_PACKAGE_BUILD_CMAKE_COMMAND, "-S", root.string(), "-B", build.string()});
    };
    generate();
    fs::remove(marker);
    run({VIX_PACKAGE_BUILD_CTEST_COMMAND, "--test-dir", build.string(), "-C", "Release", "--output-on-failure"});
    assert(read(marker) == "observed all test arguments and environment\n");
    const auto rejected_test = [&](std::string_view evidence) {
      vix::engine::process::Command command;
      command.argv = {VIX_PACKAGE_BUILD_CTEST_COMMAND, "--test-dir", build.string(), "-C", "Release", "--output-on-failure"};
      const auto observed = vix::engine::process::execute(command);
      if (observed.success() || observed.output.find(evidence) == std::string::npos)
        std::cerr << observed.output;
      assert(!observed.success() && observed.output.find(evidence) != std::string::npos);
      return observed.output;
    };
    project.tests.front().expectedExitCode = 18;
    generate(); rejected_test("Expected exit 18, observed '17'");
#ifndef _WIN32
    project.tests.front().expectedExitCode = 1;
    project.tests.front().environment.emplace_back("VIX_TEST_MODE", "signal");
    generate(); const auto signalled = rejected_test("Expected exit 1, observed");
    assert(signalled.find("validated inputs before signaling") != std::string::npos);
    assert(signalled.find("Subprocess terminated") != std::string::npos);
    project.tests.front().environment.pop_back();
#endif
    project.tests.front().expectedExitCode = 17;
    project.tests.front().environment.emplace_back("VIX_TEST_MODE", "wait");
    project.tests.front().timeout = std::chrono::milliseconds{250};
    fs::remove(marker);
    generate(); const auto expired = rejected_test("timeout");
    assert(expired.find("validated inputs before waiting") != std::string::npos);
    assert(!fs::exists(marker));
    project.tests.front().environment.pop_back();
    project.tests.front().timeout = std::chrono::seconds{5};
    project.tests.front().runner = {testRunner.string(), "--fixture-runner", "runner; $<CONFIG> with space"};
    for (const int expected : {0, 17})
    {
      project.tests.front().expectedExitCode = expected;
      for (auto &[name, value] : project.tests.front().environment)
        if (name == "VIX_TEST_EXIT") value = std::to_string(expected);
      fs::remove(marker);
      generate();
      run({VIX_PACKAGE_BUILD_CTEST_COMMAND, "--test-dir", build.string(), "-C", "Release", "--output-on-failure"});
      assert(read(marker) == "observed all test arguments and environment\n");
    }
    project.tests.front().runner = {"/vix-test-runner-that-does-not-exist"};
    project.tests.front().expectedExitCode = 127;
    fs::remove(marker); generate(); rejected_test("Expected exit 127");
    assert(!fs::exists(marker));
  }
}

int main(int argc, char **argv)
{
  if (argc == 2 && std::string_view{argv[1]} == "--host-command-contract")
  {
    const auto require = [](bool value, const char *message) {
      if (!value) throw std::runtime_error(message);
    };
    vix::cli::tests::DistributionTestDirectory temporary{"host-command-graph"};
    auto parsed = parse_native_manifest_text(
        "format=2\ntargets=[]\n[project]\nname=\"host-command\"\n"
        "[[tests]]\nname=\"check\"\ncommand=[\"host-tool\"]\n");
    require(parsed.valid(), "host command fixture did not parse");
    const auto serialized = serialize_native_manifest(*parsed.value);
    require(serialized.valid(), "host command fixture did not serialize");
    const auto roundTrip = parse_native_manifest_text(*serialized.text);
    require(roundTrip.valid() && roundTrip.value->tests.front().command == parsed.value->tests.front().command &&
        roundTrip.value->tests.front().target.empty(), "manifest mutation lost or conflicted with the command field");
    Lockfile lock;
    lock.rootRequirementsDigest = project_requirements_digest(*parsed.value);
    auto graph = resolve_package_build_graph(*parsed.value, temporary.root, lock, {});
    require(graph.valid() && graph.resolvedTargets.empty(), "target-free command required an unrelated target");
    const auto projection = generate_package_build_graph(*parsed.value, graph, vix::engine::SanitizerMode::None);
    require(!projection.valid() && !projection.cmakeLists && std::any_of(projection.issues.begin(), projection.issues.end(),
        [](const auto &issue) { return issue.subject == "check.command"; }), "CMake projection silently accepted a host command");
    NativeTarget target;
    target.name = "artifact";
    target.kind = TargetKind::static_library;
    target.sources = {"artifact.cpp"};
    target.defaultBuild = false;
    parsed.value->targets.push_back(std::move(target));
    std::ofstream source(temporary.root / "artifact.cpp");
    source << "int artifact(){return 0;}\n";
    source.close();
    require(!source.fail(), "could not write owned artifact source");
    parsed.value->tests.front().artifactArguments = {{0, "artifact"}};
    graph = resolve_package_build_graph(*parsed.value, temporary.root, lock, {});
    require(graph.valid() && graph.resolvedTargets.size() == 1, "host command artifact dependency was rejected");
    return 0;
  }
  if (argc > 1)
  {
    if (argc < 4 || std::string_view{argv[1]} != "--fixture-runner" ||
        std::string_view{argv[2]} != "runner; $<CONFIG> with space") return 222;
    vix::engine::process::Command command;
    command.argv.assign(argv + 3, argv + argc);
    const auto observed = vix::engine::process::execute(command);
    std::cout << observed.output;
    return observed.started ? observed.exitCode : 223;
  }
  integration_and_failure_tests();
  literal_test_registration_bridge(fs::absolute(argv[0]));
  native_feature_projects_and_exports();
  unsupported_cmake_projection_fails_explicitly();
}
