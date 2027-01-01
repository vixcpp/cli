#include <vix/cli/distribution/NativeSdkExport.hpp>
#include <vix/cli/distribution/NativeSdkAssembly.hpp>
#include <vix/cli/distribution/NativeSdkCmake.hpp>
#include <vix/cli/project/native/SdkUsage.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeSdkProject.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/ExecutableLookup.hpp>
#include <nlohmann/json.hpp>
#include "DistributionTestDirectory.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#if defined(__linux__)
#include <dlfcn.h>
#endif

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace d = vix::cli::distribution;
namespace u = vix::cli::util;
namespace
{
  unsigned checks = 0;
  void require(bool value, const std::string &message)
  { ++checks; if (!value) throw std::runtime_error(message); }
  void write(const fs::path &file, std::string_view text)
  {
    fs::create_directories(file.parent_path());
    std::ofstream output(file, std::ios::binary); output << text; output.close();
    require(output.good(), "cannot write native SDK export fixture");
  }
  void check(const vix::engine::NativeBuildResult &result)
  {
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults)
        std::cerr << task.errorMessage << '\n' << task.stdoutEvidence << task.stderrEvidence << '\n';
    }
    require(result.success(), "fixture native build failed");
  }
}
int main(int argc, char **argv)
try
{
#if defined(__linux__)
  if (argc == 3 && std::string_view{argv[1]} == "--load-sdk-runtime")
  {
    void *image = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    if (!image) { std::cerr << dlerror() << '\n'; return 1; }
    const auto symbol = dlsym(image, "dynamic_value");
    const bool valid = symbol && reinterpret_cast<int (*)()>(symbol)() == 1;
    dlclose(image);
    return valid ? 0 : 1;
  }
#endif
#ifndef _WIN32
  // Test-only compiler wrapper with an observable alternate ABI default. All tool
  // execution still uses the installed compiler and Engine's process layer.
  if (argc > 1)
  {
    vix::engine::process::Command command;
    command.argv = {VIX_CLI_TEST_COMPILER, u::native_path_from_text(argv[0]).filename() == "ABI one compiler" ?
        "-D_GLIBCXX_USE_CXX11_ABI=1" : "-D_GLIBCXX_USE_CXX11_ABI=0"};
    command.mergeStdErr = false;
    for (int index = 1; index < argc; ++index) command.argv.emplace_back(argv[index]);
    const auto result = vix::engine::process::observe(command);
    std::cout << result.stdoutEvidence; std::cerr << result.stderrEvidence;
    return result.started && result.errorMessage.empty() ? result.exitCode : 1;
  }
#else
  (void)argc; (void)argv;
#endif
  vix::cli::tests::DistributionTestDirectory fixture{"native-sdk-export"};
  {
    n::NativeToolchainIdentity facts;
    facts.compilerFamily = "clang"; facts.compilerVersion = "fixture-version";
    for (const auto &[triple, label] : std::map<std::string, std::string>{{"aarch64-linux-android21", "android-arm64-v8a-api21"},
        {"x86_64-linux-android21", "android-x86_64-api21"}, {"wasm32-wasip2", "wasm32-wasip2"}})
    {
      facts.compilerTarget = triple;
      const auto identity = d::project_native_target_sdk_identity(facts, {1, 2, 3, {}});
      require(identity.valid() && identity.value->find("target = \"" + label + "\"") != identity.value->npos &&
          identity.value->find("version = \"1.2.3\"") != identity.value->npos,
          "native target SDK identity lost its actual architecture/API/environment facts");
    }
    for (const auto triple : {"unknown-platform", "aarch64-linux-android", "wasm32-wasip1"})
    {
      facts.compilerTarget = triple;
      require(!d::project_native_target_sdk_identity(facts, {1, 2, 3, {}}).valid(),
          "incomplete target SDK facts invented a distribution identity");
    }
    facts.compilerTarget = "x86_64-linux-gnu";
    const auto host = d::project_native_target_sdk_identity(facts, {1, 2, 3, {}});
    require(host.valid() && host.value->empty(), "host SDK invented a cross-target identity");
  }
  const auto root = fs::canonical(fixture.root) / fs::path{u8"source space é"};
  write(root / "vix.toml", R"(format=2
[project]
name="sdk-export-fixture"
[[workspace.members]]
name="api"
path="api"
[[workspace.members]]
name="provider"
path="provider"
[[targets]]
name="sdk"
kind="interface"
[[targets.local-uses]]
member="api"
target="library"
visibility="interface"
[[targets.local-uses]]
member="api"
target="dynamic"
visibility="interface"
)");
  write(root / "api/vix.toml", R"(format=2
[project]
name="api"
cxx-standard="c++20"
[[targets]]
name="standard"
kind="interface"
includes={interface=["include"]}
definitions={interface=["SDK_VISIBLE=1", "SDK_LITERAL=\"literal;$<CONFIG>\""]}
compile={interface={exceptions=false,rtti=false}}
uses={interface=["provider-headers"]}
[[targets.public-headers]]
root="include"
files=["vix/fixture.hpp"]
[[targets]]
name="provider-headers"
kind="interface"
system-includes={interface=["system include"]}
[[targets.public-headers]]
root="system include"
files=["provider_public.h"]
[[targets]]
name="library"
kind="static"
sources=["library.cpp"]
interprocedural-optimization=false
uses={public=["standard"]}
definitions={private=["PRIVATE_POLICY=1"]}
[[targets.local-uses]]
member="provider"
target="provider"
visibility="private"
[[targets]]
name="dynamic"
kind="shared"
sources=["dynamic.cpp"]
system-includes={public=["system include"]}
uses={public=["standard"]}
[[targets.public-headers]]
root="system include"
files=["provider_public.h"]
[[targets.local-uses]]
member="provider"
target="runtime"
visibility="private"
)");
  write(root / "provider/vix.toml", R"(format=2
[project]
name="provider"
c-standard="c11"
[[targets]]
name="provider"
kind="static"
sources=["provider.c"]
includes={public=["private include"]}
definitions={public=["PROVIDER_POLICY=1"]}
[[targets]]
name="runtime"
kind="shared"
sources=["runtime.c"]
uses={private=["runtime-leaf"]}
[[targets]]
name="runtime-leaf"
kind="shared"
sources=["runtime-leaf.c"]
)");
  write(root / "api/include/vix/fixture.hpp", R"(#pragma once
#include <string>
#include <provider_public.h>
#ifdef SDK_WARN_OWN_HEADER
inline int sdk_header_warning(){int unused_sdk_variable=0; return 42;}
#endif
int sdk_value();
std::string sdk_text();
#if defined(_WIN32)
#define SDK_IMPORT __declspec(dllimport)
#else
#define SDK_IMPORT
#endif
extern "C" SDK_IMPORT int dynamic_value();
)");
  write(root / "api/system include/provider_public.h", R"(#pragma once
#define SDK_PROVIDER_VALUE 42
#ifdef __cplusplus
inline int provider_header_warning(){int unused_provider_variable=0; return SDK_PROVIDER_VALUE;}
#endif
)");
  const std::string librarySource = R"(#include <vix/fixture.hpp>
#include <provider.h>
#ifndef PROVIDER_POLICY
#error private provider requirements were lost
#endif
int sdk_value(){return provider_value()+1;}
std::string sdk_text(){return "forty-two";}
)";
  write(root / "api/library.cpp", librarySource);
  write(root / "api/dynamic.cpp", R"(#if defined(_WIN32)
#define SDK_EXPORT __declspec(dllexport)
#else
#define SDK_EXPORT
#endif
extern "C" int provider_runtime(void);
extern "C" SDK_EXPORT int dynamic_value(){return provider_runtime();}
)");
  write(root / "provider/private include/provider.h", R"(#ifdef __cplusplus
extern "C" {
#endif
int provider_value(void);
#ifdef __cplusplus
}
#endif
)");
  write(root / "provider/provider.c", "#include <provider.h>\nint provider_value(void){return 40;}\n");
  write(root / "provider/runtime.c", R"(#if defined(_WIN32)
#define API __declspec(dllexport)
#else
#define API
#endif
int runtime_leaf(void);
API int provider_runtime(void){return runtime_leaf();}
)");
  write(root / "provider/runtime-leaf.c", R"(#if defined(_WIN32)
#define API __declspec(dllexport)
#else
#define API
#endif
API int runtime_leaf(void){return 1;}
)");
  const auto workspace = n::load_native_workspace(root);
  require(workspace.valid(), "native SDK workspace did not load");
  vix::engine::NativeBuildRequest request;
  request.projectRoot = root; request.target = "sdk"; request.profile = "release"; request.jobs = 1;
  request.compiler = VIX_CLI_TEST_COMPILER; request.cCompiler = VIX_CLI_TEST_C_COMPILER;
  request.controls.retainInputSnapshots = true;
  vix::engine::Engine engine;
  const auto built = engine.build(request); check(built);
  const std::map<std::string, std::string> components{{"Standard", "api::standard"},
      {"Files", "api::library"}, {"Process", "api::dynamic"}};
  const auto projected = d::project_native_sdk_export(*workspace.value, built, components);
  if (!projected.valid()) std::cerr << projected.error->message << '\n';
  require(projected.valid(), "native SDK export projection failed");
  const bool libstdcxx = built.context.toolchain.cxxStandardLibrary == "libstdc++";
  require(projected.value->project.targets.size() == (libstdcxx ? 10u : 9u) && projected.value->components.size() == 3,
      "SDK projection omitted a private static dependency or invented a target");
  require(projected.value->artifactDigests.size() >= 3, "SDK machine files lack their content assertions");
  const auto prefix = fixture.root / fs::path{u8"SDK préfixe"};
  fs::create_directory(prefix);
  unsigned headers = 0, cLibraries = 0;
  for (const auto &file : projected.value->files)
  {
    require(file.destination.find("provider.h") == file.destination.npos &&
        file.destination.find(".cpp") == file.destination.npos, "SDK included private headers or implementation sources");
    const auto destination = prefix / u::native_path_from_text(file.destination);
    fs::create_directories(destination.parent_path()); fs::copy_file(file.source, destination);
    require(vix::engine::sha256_file(destination) == file.sha256, "projected SDK bytes differ from their observed content");
    if (file.destination.starts_with("include/")) ++headers;
  }
  require(headers == 2, "shared public header inventory was duplicated or a provider header was omitted");
  bool separateSystemRoot = false;
  for (const auto &target : projected.value->project.targets)
    for (const auto &include : target.includes)
      if (include.system)
        for (const auto &path : include.paths)
        {
          require(path.starts_with("include/system/") && path != "include",
              "SDK provider system headers absorbed the ordinary SDK include root's warning policy");
          separateSystemRoot = true;
        }
  require(separateSystemRoot, "SDK provider header classification was lost");
  for (const auto &target : projected.value->project.targets)
    if (target.language == n::NativeLanguage::c && target.kind == n::TargetKind::static_library)
    {
      ++cLibraries;
      require(target.includes.empty() && target.definitions.empty(), "private provider compiler requirements leaked into the SDK");
    }
  require(cLibraries == 1, "native C archive lost its language-driver requirement");
  const auto document = vix::cli::project::native::serialize_native_manifest(
      vix::cli::project::native::NativeProject{projected.value->project});
  require(document.valid(), "projected SDK declarations could not be serialized");
  write(prefix / "vix.toml", *document.text);
  const auto sdk = n::load_native_sdk_project(prefix, projected.value->components, projected.value->artifactDigests, nullptr);
  require(sdk.valid(), "projected SDK does not obey the common imported project contract");
  const auto compatibility = d::project_native_sdk_cmake(*projected.value, {0, 1, 0, {}}); // Synthetic fixture version.
  if (!compatibility.valid()) std::cerr << compatibility.error->message << '\n';
  require(compatibility.valid() && compatibility.value->size() == 3, "SDK compatibility metadata could not be projected from native results");
  for (const auto &[relative, contents] : *compatibility.value)
  {
    require(contents.find(u::native_path_text(root)) == contents.npos, "SDK compatibility metadata exposes a producer source locator");
    write(prefix / u::native_path_from_text(relative), contents);
  }
  auto invalidCompatibility = *projected.value;
  invalidCompatibility.components.emplace("Engine", invalidCompatibility.components.begin()->second);
  require(!d::project_native_sdk_cmake(invalidCompatibility, {0, 1, 0, {}}).valid(),
      "SDK compatibility metadata exposed Engine through an invented SDK component");
  const auto output = fixture.root / "candidate output";
  fs::create_directory(output);
  const auto assembledPrefix = output / fs::path{u8"assembled SDK é"};
  const auto revision = vix::engine::sha256_hex(*document.text).substr(0, 40); // Synthetic fixture provenance, never a release revision.
  const auto assembled = d::assemble_native_sdk(*workspace.value, built, components, assembledPrefix, revision);
  if (!assembled.valid()) std::cerr << assembled.error->message << '\n';
  require(assembled.valid() && !assembled.value->unchanged, "native SDK candidate was not published");
  for (const auto &file : assembled.value->files)
    require(file.source == assembled.value->prefix / u::native_path_from_text(file.destination) &&
        vix::engine::sha256_file(file.source) == file.sha256, "candidate file inventory differs from the published bytes");
  {
    std::ifstream input(assembled.value->prefix / "share/vix/native-sdk-build.json", std::ios::binary);
    const auto provenance = nlohmann::json::parse(input);
    const auto &inventory = provenance.at("files");
    require(inventory.is_object() && inventory.size() + 1 == assembled.value->files.size() &&
        !inventory.contains("share/vix/native-sdk-build.json"),
        "finite SDK publication inventory omitted payloads or introduced a self-digest cycle");
    for (const auto &file : assembled.value->files)
      if (file.destination != "share/vix/native-sdk-build.json")
        require(inventory.at(file.destination).at("sha256") == file.sha256 &&
            inventory.at(file.destination).at("bytes") == fs::file_size(file.source),
            "persisted native SDK inventory differs from its observed publication");
  }
  std::string providerIssue;
  const auto installed = vix::cli::project::native::load_native_sdk_usage(assembled.value->prefix,
      {"Files", "Process"}, providerIssue, false,
      n::native_source_platform_from_compiler_target(built.context.toolchain.compilerTarget));
  require(installed && installed->nativeProject && providerIssue.empty(), "assembled SDK failed the production metadata reader");
  const auto compatibilityPrefix = output / "versioned SDK candidate";
  const n::Version sdkVersion{0, 1, 0, {}}; // Synthetic fixture version, never a Vix release.
  const auto versioned = d::assemble_native_sdk(*workspace.value, built, components, compatibilityPrefix, revision, nullptr, sdkVersion);
  if (!versioned.valid()) std::cerr << versioned.error->message << '\n';
  require(versioned.valid() && !versioned.value->unchanged &&
      fs::is_regular_file(compatibilityPrefix / "lib/cmake/Vix/VixConfig.cmake"),
      "versioned SDK transaction omitted its native-derived CMake compatibility files");
  for (const auto &file : versioned.value->files)
    require(vix::engine::sha256_file(file.source) == file.sha256, "versioned SDK candidate differs from its complete inventory");
  const auto versionedWarm = d::assemble_native_sdk(*workspace.value, built, components, compatibilityPrefix, revision, nullptr, sdkVersion);
  require(versionedWarm.valid() && versionedWarm.value->unchanged, "identical versioned SDK candidate was not reused");
  const auto differentVersion = d::assemble_native_sdk(*workspace.value, built, components, compatibilityPrefix, revision,
      nullptr, n::Version{0, 2, 0, {}});
  require(!differentVersion.valid() && differentVersion.error->code == d::ErrorCode::already_installed,
      "SDK transaction overwrote a different version's compatibility metadata");
  auto first = std::async(std::launch::async, [&] {
    return d::assemble_native_sdk(*workspace.value, built, components, assembledPrefix, revision);
  });
  auto second = std::async(std::launch::async, [&] {
    return d::assemble_native_sdk(*workspace.value, built, components, assembledPrefix, revision);
  });
  const auto one = first.get(), two = second.get();
  require(one.valid() && two.valid() && one.value->unchanged && two.value->unchanged,
      "concurrent identical SDK preparation did not reuse its immutable output");
  std::atomic<bool> cancelled{true};
  const auto cancelledPrefix = output / "cancelled SDK";
  const auto aborted = d::assemble_native_sdk(*workspace.value, built, components, cancelledPrefix, revision, &cancelled);
  require(!aborted.valid() && aborted.error->message.find("cancelled before publication") != std::string::npos &&
      !fs::exists(cancelledPrefix), "cancelled SDK preparation published an output prefix");
  const auto conflicting = output / "maintainer SDK";
  write(conflicting / "keep.txt", "maintainer content\n");
  const auto conflict = d::assemble_native_sdk(*workspace.value, built, components, conflicting, revision);
  require(!conflict.valid() && conflict.error->code == d::ErrorCode::already_installed &&
      fs::is_regular_file(conflicting / "keep.txt") && !fs::exists(conflicting / "vix.toml"),
      "SDK assembly overwrote a different preexisting directory");
  const auto inSource = d::assemble_native_sdk(*workspace.value, built, components, root / "sdk-output", revision);
  require(!inSource.valid() && inSource.error->message.find("outside every workspace source root") != std::string::npos,
      "SDK assembly could contaminate its source workspace");
  for (const auto &entry : fs::directory_iterator(output))
    require(!u::native_path_text(entry.path().filename()).starts_with(".vix-sdk-stage-"),
        "failed or reused SDK preparation left an owned staging tree");
  const auto consumer = fixture.root / "consumer";
  write(consumer / "main.cpp", R"(#include <cstdio>
#include <string_view>
#include <vix/fixture.hpp>
#ifndef SDK_VISIBLE
#error public SDK requirement missing
#endif
#ifdef PROVIDER_POLICY
#error private provider requirements leaked
#endif
#ifdef PRIVATE_POLICY
#error private compilation requirements leaked
#endif
#if SDK_PROVIDER_VALUE != 42
#error public provider header was not relocated
#endif
#if defined(__EXCEPTIONS) || defined(__GXX_RTTI) || defined(_CPPUNWIND) || defined(_CPPRTTI)
#error public scalar compilation constraints were lost
#endif
int main(){if(sdk_text()!="forty-two" || std::string_view{SDK_LITERAL}!="literal;$<CONFIG>")return 1; std::printf("%d\n",sdk_value()+dynamic_value());}
)");
  write(consumer / "vix.toml", R"(format=2
[project]
name="sdk-export-consumer"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
sdk={private=["Files","Process"]}
)");
  auto application = request; application.projectRoot = consumer; application.target = "app";
  if (built.context.toolchain.compilerFamily != "msvc") application.controls.compilerArguments = {"-Werror"};
  application.usage = *installed;
  application.configurationInputs = vix::cli::project::native::native_sdk_configuration_inputs(*installed);
  const auto executable = engine.build(application); check(executable);
  const auto binary = std::find_if(executable.plan.artifacts.begin(), executable.plan.artifacts.end(),
      [](const auto &artifact) { return artifact.target == "app"; });
  require(binary != executable.plan.artifacts.end(), "SDK consumer executable is missing");
  vix::engine::process::Command command; command.argv = {u::native_path_text(binary->path)};
  command.workingDirectory = consumer;
  const auto run = vix::engine::process::observe(command);
  require(run.started && run.exitCode == 0 && run.stdoutEvidence == "42\n", "projected SDK consumer produced an incorrect result");
  const auto warm = engine.build(application); check(warm);
  require(warm.plan.tasks.empty(), "projected SDK consumer repeated work on an unchanged build");
  if (built.context.toolchain.compilerFamily != "msvc")
  {
    auto warningRequest = application;
    warningRequest.controls.compilerArguments.push_back("-DSDK_WARN_OWN_HEADER=1");
    const auto warning = engine.build(warningRequest);
    require(!warning.success() && std::any_of(warning.execution.taskResults.begin(), warning.execution.taskResults.end(), [](const auto &task) {
          return (task.stdoutEvidence + task.stderrEvidence).find("unused_sdk_variable") != std::string::npos;
        }), "ordinary SDK headers lost native warning diagnostics after a system provider was included");
  }
  if (const auto cmake = vix::engine::resolve_executable_on_path("cmake", fixture.root))
  {
    const auto cmakeSource = fixture.root / "CMake consumer", cmakeBuild = fixture.root / "CMake build";
    const std::string cmakeProject = R"(cmake_minimum_required(VERSION 3.23)
project(NativeSdkConsumer LANGUAGES CXX)
find_package(Vix 0.1.0 EXACT CONFIG REQUIRED COMPONENTS Standard Files Process)
find_package(Vix CONFIG REQUIRED COMPONENTS Files)
if(TARGET vix::engine OR TARGET vix::diagnostics)
  message(FATAL_ERROR "Internal Engine or Diagnostics API leaked into the official SDK")
endif()
get_target_property(kind vix::vix_files TYPE)
if(NOT kind STREQUAL "STATIC_LIBRARY")
  message(FATAL_ERROR "Canonical SDK target lost its actual library kind")
endif()
add_executable(consumer main.cpp)
target_link_libraries(consumer PRIVATE vix::vix_files vix::vix_process)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(consumer PRIVATE -Wall -Wextra -Werror)
endif()
if(WIN32)
  add_custom_command(TARGET consumer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:consumer> $<TARGET_FILE_DIR:consumer>
    COMMAND_EXPAND_LISTS)
endif()
)";
    write(cmakeSource / "CMakeLists.txt", cmakeProject);
    fs::copy_file(consumer / "main.cpp", cmakeSource / "main.cpp");
    const auto invoke = [&](std::vector<std::string> arguments, std::string_view expectedFailure = {}) {
      vix::engine::process::Command external;
      external.argv = std::move(arguments); external.workingDirectory = fixture.root;
      vix::engine::process::ObservationOptions options; options.timeout = std::chrono::seconds{30}; options.ownProcessGroup = true;
      const auto result = vix::engine::process::observe(external, options);
      if (!expectedFailure.empty())
      {
        require(result.started && result.exitCode != 0 && !result.timedOut &&
            (result.stdoutEvidence + result.stderrEvidence).find(expectedFailure) != std::string::npos,
            "external CMake SDK admission failed for an unexpected reason or accepted invalid content");
        return;
      }
      if (!result.started || result.exitCode != 0) std::cerr << result.errorMessage << result.stdoutEvidence << result.stderrEvidence;
      require(result.started && result.exitCode == 0 && !result.timedOut, "external CMake SDK consumer command failed");
    };
    std::vector<std::string> configure{u::native_path_text(*cmake), "-S", u::native_path_text(cmakeSource), "-B", u::native_path_text(cmakeBuild),
        "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_CXX_COMPILER=" VIX_CLI_TEST_COMPILER, "-DCMAKE_PREFIX_PATH=" + u::native_path_text(compatibilityPrefix)};
    if (built.context.toolchain.compilerFamily == "msvc") configure.emplace_back("-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL");
    invoke(configure);
    invoke({u::native_path_text(*cmake), "--build", u::native_path_text(cmakeBuild), "--parallel", "1", "--config", "Release"});
    const auto cmakeBinary = fs::is_regular_file(cmakeBuild / "consumer") ? cmakeBuild / "consumer" :
        fs::is_regular_file(cmakeBuild / "consumer.exe") ? cmakeBuild / "consumer.exe" : cmakeBuild / "Release/consumer.exe";
    vix::engine::process::Command external; external.argv = {u::native_path_text(cmakeBinary)};
    const auto executed = vix::engine::process::observe(external);
    require(executed.started && executed.exitCode == 0 && executed.stdoutEvidence == "42\n",
        "CMake SDK consumer lost literal data, native usage, private linkage or runtime behavior");
    if (built.context.toolchain.compilerFamily != "msvc")
    {
      std::ifstream originalMain(cmakeSource / "main.cpp", std::ios::binary);
      const std::string mainBytes{std::istreambuf_iterator<char>{originalMain}, std::istreambuf_iterator<char>{}};
      originalMain.close();
      write(cmakeSource / "main.cpp", "#define SDK_WARN_OWN_HEADER 1\n" + mainBytes);
      invoke({u::native_path_text(*cmake), "--build", u::native_path_text(cmakeBuild), "--parallel", "1", "--config", "Release"},
          "unused_sdk_variable");
      write(cmakeSource / "main.cpp", mainBytes);
      invoke({u::native_path_text(*cmake), "--build", u::native_path_text(cmakeBuild), "--parallel", "1", "--config", "Release"});
    }
    const auto processTarget = projected.value->components.at("Process");
    std::string runtimeCopy;
    for (const auto &target : projected.value->project.targets)
      if (target.kind == n::TargetKind::shared_library && target.name != processTarget && target.runtime)
      { runtimeCopy = "lib/" + processTarget + '/' + target.runtime->name; break; }
    require(!runtimeCopy.empty() && fs::is_regular_file(compatibilityPrefix / u::native_path_from_text(runtimeCopy)),
        "SDK shared image lost its loader-relative transitive runtime projection");
    const auto runtimeFile = compatibilityPrefix / u::native_path_from_text(runtimeCopy);
    const auto heldRuntime = fs::path{runtimeFile}.concat(".held");
#if defined(__linux__)
    const auto dynamic = std::find_if(projected.value->project.targets.begin(), projected.value->project.targets.end(),
        [&](const auto &target) { return target.name == processTarget; });
    require(dynamic != projected.value->project.targets.end() && dynamic->artifact, "runtime fixture lost its imported shared image");
    vix::engine::process::Command runtimeCommand;
    runtimeCommand.argv = {u::native_path_text(fs::absolute(u::native_path_from_text(argv[0]))), "--load-sdk-runtime",
        u::native_path_text(compatibilityPrefix / u::native_path_from_text(*dynamic->artifact))};
    const auto intact = vix::engine::process::observe(runtimeCommand);
    require(intact.started && intact.exitCode == 0, "fresh loader process could not consume the SDK shared runtime closure");
#endif
    fs::rename(runtimeFile, heldRuntime);
#if defined(__linux__)
    if (n::native_source_platform_from_compiler_target(built.context.toolchain.compilerTarget).operatingSystem == n::NativeOperatingSystem::linux_)
    {
      const auto absent = vix::engine::process::observe(runtimeCommand);
      require(absent.started && absent.exitCode != 0 &&
          (absent.stdoutEvidence + absent.stderrEvidence).find(u::native_path_text(runtimeFile.filename())) != std::string::npos,
          "ELF runtime fixture did not exercise its actual loader-relative shared dependency");
    }
#endif
    invoke(configure, "Vix SDK inventory file is missing");
    fs::rename(heldRuntime, runtimeFile);
    auto missingComponent = cmakeProject;
    const auto package = missingComponent.find("Standard Files Process");
    require(package != std::string::npos, "CMake fixture lost its explicit component selection");
    missingComponent.replace(package, std::string{"Standard Files Process"}.size(), "Engine");
    write(cmakeSource / "CMakeLists.txt", missingComponent);
    invoke(configure, "Vix SDK component is unavailable: Engine");
    auto wrongVersion = cmakeProject;
    const auto versionRequest = wrongVersion.find("0.1.0 EXACT");
    require(versionRequest != std::string::npos, "CMake fixture lost its exact version request");
    wrongVersion.replace(versionRequest, std::string{"0.1.0 EXACT"}.size(), "0.2.0");
    write(cmakeSource / "CMakeLists.txt", wrongVersion);
    invoke(configure, "Could not find a configuration file");
    auto excludedVersion = cmakeProject;
    excludedVersion.replace(versionRequest, std::string{"0.1.0 EXACT"}.size(), "0.0.0...<0.1.0");
    write(cmakeSource / "CMakeLists.txt", excludedVersion);
    invoke(configure, "Could not find a configuration file");
    write(cmakeSource / "CMakeLists.txt", cmakeProject);
    const auto prerelease = d::project_native_sdk_cmake(*projected.value, {0, 1, 0, "candidate"});
    require(prerelease.valid(), "SDK prerelease fixture metadata could not be projected");
    const std::string versionFile = "lib/cmake/Vix/VixConfigVersion.cmake";
    write(compatibilityPrefix / u::native_path_from_text(versionFile), prerelease.value->at(versionFile));
    invoke(configure, "Could not find a configuration file");
    auto unversionedCandidate = cmakeProject;
    unversionedCandidate.erase(versionRequest, std::string{"0.1.0 EXACT "}.size());
    write(cmakeSource / "CMakeLists.txt", unversionedCandidate);
    invoke(configure);
    auto zeroVersion = cmakeProject;
    zeroVersion.replace(versionRequest, std::string{"0.1.0 EXACT"}.size(), "0");
    write(cmakeSource / "CMakeLists.txt", zeroVersion);
    invoke(configure, "Could not find a configuration file");
    write(cmakeSource / "CMakeLists.txt", cmakeProject);
    write(compatibilityPrefix / u::native_path_from_text(versionFile), compatibility.value->at(versionFile));
    std::ifstream originalHeader(compatibilityPrefix / "include/vix/fixture.hpp", std::ios::binary);
    const std::string headerBytes{std::istreambuf_iterator<char>{originalHeader}, std::istreambuf_iterator<char>{}};
    originalHeader.close();
    write(compatibilityPrefix / "include/vix/fixture.hpp", headerBytes + "\n// corrupted SDK fixture\n");
    invoke(configure, "Vix SDK inventory content changed");
    write(compatibilityPrefix / "include/vix/fixture.hpp", headerBytes);
    write(compatibilityPrefix / "vix.toml", *document.text + "\n# stale SDK document\n");
    invoke(configure, "Vix SDK inventory content changed");
    write(compatibilityPrefix / "vix.toml", *document.text);
    invoke(configure);
    const auto relocated = fixture.root / fs::path{u8"relocated SDK space é"};
    fs::copy(compatibilityPrefix, relocated, fs::copy_options::recursive);
    const auto relocatedBuild = fixture.root / "relocated CMake build";
    auto relocatedConfigure = configure;
    for (auto &argument : relocatedConfigure)
    {
      if (argument == u::native_path_text(cmakeBuild)) argument = u::native_path_text(relocatedBuild);
      else if (argument.starts_with("-DCMAKE_PREFIX_PATH=")) argument = "-DCMAKE_PREFIX_PATH=" + u::native_path_text(relocated);
    }
    invoke(std::move(relocatedConfigure));
    invoke({u::native_path_text(*cmake), "--build", u::native_path_text(relocatedBuild), "--parallel", "1", "--config", "Release"});
    const auto relocatedBinary = fs::relative(cmakeBinary, cmakeBuild);
    external.argv = {u::native_path_text(relocatedBuild / relocatedBinary)};
    const auto relocatedRun = vix::engine::process::observe(external);
    require(relocatedRun.started && relocatedRun.exitCode == 0 && relocatedRun.stdoutEvidence == "42\n",
        "relocated CMake SDK consumer retained stale paths or runtime requirements");
    std::cout << "External CMake SDK consumer PASS\n";
  }
  else std::cout << "External CMake SDK consumer NOT RUN: CMake is unavailable\n";
  const auto producerWarm = engine.build(request); check(producerWarm);
  require(producerWarm.plan.tasks.empty() && producerWarm.plan.libstdcxxAbiRequirements == built.plan.libstdcxxAbiRequirements,
      "cache-only producer plan lost its retained ABI evidence");
  const auto internal = d::project_native_sdk_export(*workspace.value, built, {{"Engine", "api::library"}});
  require(!internal.valid() && internal.error->message.find("official Vix SDK catalog") != std::string::npos,
      "SDK export silently exposed a component outside the official SDK contract");
  auto incomplete = built; incomplete.plan.artifacts.clear();
  const auto missing = d::project_native_sdk_export(*workspace.value, incomplete, components);
  require(!missing.valid() && missing.error->message.find("lacks its native build artifact") != std::string::npos,
      "SDK projection accepted a library absent from the successful native result");
  auto unretained = built; unretained.verifiedInputSnapshots.clear();
  require(!d::project_native_sdk_export(*workspace.value, unretained, components).valid(),
      "SDK projection accepted an unretained successful result");
  if (libstdcxx)
  {
    auto missingAbi = built; missingAbi.plan.libstdcxxAbiRequirements.clear();
    const auto missingEvidence = d::project_native_sdk_export(*workspace.value, missingAbi, components);
    require(!missingEvidence.valid() && missingEvidence.error->message.find("lacks a known retained libstdc++ ABI setting") != std::string::npos,
        "SDK export certified missing producer ABI evidence");
    auto unknownAbi = built;
    for (auto &[target, abi] : unknownAbi.plan.libstdcxxAbiRequirements) { (void)target; abi.clear(); }
    const auto unknownEvidence = d::project_native_sdk_export(*workspace.value, unknownAbi, components);
    require(!unknownEvidence.valid() && unknownEvidence.error->message.find("lacks a known retained libstdc++ ABI setting") != std::string::npos,
        "SDK export certified unknown producer ABI evidence");
  }
  write(root / "api/library.cpp", "int sdk_value(){return 99;}\n");
  const auto changed = d::project_native_sdk_export(*workspace.value, built, components);
  require(!changed.valid() && changed.error->message.find("successful build inputs changed") != std::string::npos,
      "SDK export certified sources changed after the successful build");
  if (libstdcxx)
  {
    const std::string alternateAbi = built.context.toolchain.libstdcxxAbi == "1" ? "0" : "1";
    write(root / "api/library.cpp", librarySource);
    std::ifstream manifestFile(root / "api/vix.toml", std::ios::binary);
    const std::string original{std::istreambuf_iterator<char>{manifestFile}, std::istreambuf_iterator<char>{}};
    auto abiManifest = original;
    const auto privatePolicy = abiManifest.find("PRIVATE_POLICY=1");
    require(privatePolicy != std::string::npos, "ABI fixture lost its private compiler definition");
    abiManifest.replace(privatePolicy, std::string{"PRIVATE_POLICY=1"}.size(), "PRIVATE_POLICY=1\",\"_GLIBCXX_USE_CXX11_ABI=" + alternateAbi);
    write(root / "api/vix.toml", abiManifest);
    const auto mixedWorkspace = n::load_native_workspace(root);
    require(mixedWorkspace.valid(), "mixed ABI SDK fixture did not load");
    const auto mixedBuild = engine.build(request); check(mixedBuild);
    const auto mixed = d::project_native_sdk_export(*mixedWorkspace.value, mixedBuild, components);
    require(!mixed.valid() && mixed.error->message.find("incompatible libstdc++ ABI settings") != std::string::npos,
        "SDK export certified incompatible private ABI settings as one compiler-default ABI");
    const auto dynamicSource = abiManifest.find("sources=[\"dynamic.cpp\"]");
    require(dynamicSource != std::string::npos, "ABI fixture lost its dynamic library declaration");
    abiManifest.insert(dynamicSource, "definitions={private=[\"_GLIBCXX_USE_CXX11_ABI=" + alternateAbi + "\"]}\n");
    write(root / "api/vix.toml", abiManifest);
    const auto abiWorkspace = n::load_native_workspace(root);
    require(abiWorkspace.valid(), "alternate-ABI SDK fixture did not load");
    const auto abiBuild = engine.build(request); check(abiBuild);
    const auto abiExport = d::project_native_sdk_export(*abiWorkspace.value, abiBuild, components);
    require(abiExport.valid() && abiExport.value->effectiveLibstdcxxAbi == alternateAbi &&
        abiExport.value->toolchain.libstdcxxAbi == built.context.toolchain.libstdcxxAbi,
        "SDK export confused explicit private ABI settings with the observed compiler default");
    const auto abiPrefix = output / "alternate ABI SDK";
    const auto abiAssembly = d::assemble_native_sdk(*abiWorkspace.value, abiBuild, components, abiPrefix, revision);
    if (!abiAssembly.valid()) std::cerr << abiAssembly.error->message << '\n';
    require(abiAssembly.valid(), "alternate-ABI SDK could not be assembled");
    providerIssue.clear();
    const auto abiUsage = vix::cli::project::native::load_native_sdk_usage(abiPrefix, {"Files", "Process"}, providerIssue, false,
        n::native_source_platform_from_compiler_target(abiBuild.context.toolchain.compilerTarget));
    require(abiUsage && abiUsage->libstdcxxAbi == alternateAbi, "published SDK metadata retained the compiler default instead of its actual ABI setting");
    application.usage = *abiUsage;
    application.configurationInputs = vix::cli::project::native::native_sdk_configuration_inputs(*abiUsage);
    const auto incompatible = engine.build(application);
    require(!incompatible.success() && incompatible.diagnostic.find("libstdc++ ABI") != std::string::npos &&
        incompatible.execution.taskResults.empty(), "incompatible SDK ABI was not rejected before compilation");
#ifndef _WIN32
    const auto wrapper = fixture.root / (alternateAbi == "0" ? "ABI zero compiler" : "ABI one compiler");
    fs::copy_file(fs::absolute(u::native_path_from_text(argv[0])), wrapper);
    application.compiler = u::native_path_text(wrapper);
    const auto wrapperIdentity = n::native_toolchain_identity(consumer, application.compiler);
    if (wrapperIdentity.libstdcxxAbi != alternateAbi || !wrapperIdentity.dataLayout.valid())
      std::cerr << "fixture wrapper observation: family=" << wrapperIdentity.compilerFamily << " target=" << wrapperIdentity.compilerTarget
          << " library=" << wrapperIdentity.cxxStandardLibrary << " ABI=" << wrapperIdentity.libstdcxxAbi
          << " layout=" << wrapperIdentity.dataLayout.identity() << '\n';
    require(wrapperIdentity.libstdcxxAbi == alternateAbi && wrapperIdentity.dataLayout.valid(),
        "fixture compiler wrapper did not establish a compatible observable ABI environment");
    const auto compatible = engine.build(application); check(compatible);
    require(compatible.context.toolchain.libstdcxxAbi == alternateAbi, "fixture compiler wrapper did not establish its effective default ABI");
    const auto compatibleBinary = std::find_if(compatible.plan.artifacts.begin(), compatible.plan.artifacts.end(),
        [](const auto &artifact) { return artifact.target == "app"; });
    require(compatibleBinary != compatible.plan.artifacts.end(), "alternate-ABI SDK consumer lacks its executable");
    command.argv = {u::native_path_text(compatibleBinary->path)};
    const auto compatibleRun = vix::engine::process::observe(command);
    require(compatibleRun.started && compatibleRun.exitCode == 0 && compatibleRun.stdoutEvidence == "42\n",
        "compatible alternate-ABI SDK consumer did not execute its std::string interface correctly");
    const auto compatibleWarm = engine.build(application); check(compatibleWarm);
    require(compatibleWarm.plan.tasks.empty(), "compatible alternate-ABI SDK consumer repeated work");
#endif
    const auto abiWarm = engine.build(request); check(abiWarm);
    require(abiWarm.plan.tasks.empty() && abiWarm.plan.libstdcxxAbiRequirements == abiBuild.plan.libstdcxxAbiRequirements,
        "warm alternate-ABI producer lost its effective compilation settings");
  }
  std::cout << checks << " native SDK export checks passed\n";
  return 0;
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
