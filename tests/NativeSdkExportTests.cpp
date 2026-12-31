#include <vix/cli/distribution/NativeSdkExport.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeSdkProject.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ContentHash.hpp>
#include "DistributionTestDirectory.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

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
      for (const auto &task : result.execution.taskResults) std::cerr << task.stderrEvidence << '\n';
    }
    require(result.success(), "fixture native build failed");
  }
}
int main()
try
{
  vix::cli::tests::DistributionTestDirectory fixture{"native-sdk-export"};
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
definitions={interface=["SDK_VISIBLE=1"]}
[[targets.public-headers]]
root="include"
files=["vix/fixture.hpp"]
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
uses={public=["standard"]}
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
)");
  write(root / "api/include/vix/fixture.hpp", R"(#pragma once
int sdk_value();
#if defined(_WIN32)
#define SDK_IMPORT __declspec(dllimport)
#else
#define SDK_IMPORT
#endif
extern "C" SDK_IMPORT int dynamic_value();
)");
  write(root / "api/library.cpp", R"(#include <vix/fixture.hpp>
#include <provider.h>
#ifndef PROVIDER_POLICY
#error private provider requirements were lost
#endif
int sdk_value(){return provider_value()+1;}
)");
  write(root / "api/dynamic.cpp", R"(#if defined(_WIN32)
#define SDK_EXPORT __declspec(dllexport)
#else
#define SDK_EXPORT
#endif
extern "C" SDK_EXPORT int dynamic_value(){return 1;}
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
  require(projected.value->project.targets.size() == 6 && projected.value->components.size() == 3,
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
  require(headers == 1, "shared public header inventory was duplicated");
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
  const auto consumer = fixture.root / "consumer";
  write(consumer / "main.cpp", R"(#include <cstdio>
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
int main(){std::printf("%d\n",sdk_value()+dynamic_value());}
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
  n::NativeSdkUsage usage;
  usage.prefix = fs::canonical(prefix); usage.nativeProject = sdk.value; usage.fingerprint = sdk.value->identity();
  usage.compilerTarget = projected.value->toolchain.compilerTarget;
  usage.targetPlatform = n::native_source_platform_from_compiler_target(usage.compilerTarget);
  usage.cxxStandardLibrary = projected.value->toolchain.cxxStandardLibrary;
  usage.libstdcxxAbi = projected.value->toolchain.libstdcxxAbi;
  application.usage = usage;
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
  write(root / "api/library.cpp", "int sdk_value(){return 99;}\n");
  const auto changed = d::project_native_sdk_export(*workspace.value, built, components);
  require(!changed.valid() && changed.error->message.find("successful build inputs changed") != std::string::npos,
      "SDK export certified sources changed after the successful build");
  std::cout << checks << " native SDK export checks passed\n";
  return 0;
}
catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
