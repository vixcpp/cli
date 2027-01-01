#include "../tools/vix-package-source/NativePackageCmake.hpp"
#include <vix/engine/NativeManifest.hpp>
#include <iostream>
#include <stdexcept>

namespace n = vix::engine::native;
namespace d = vix::cli::project::native::detail;

namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
  template <typename Operation> void rejects(Operation operation, const char *reason)
  {
    try { operation(); }
    catch (const std::runtime_error &error)
    {
      if (std::string{error.what()}.find(reason) == std::string::npos)
        throw std::runtime_error("unexpected compatibility rejection: " + std::string{error.what()});
      return;
    }
    throw std::runtime_error("unsupported source compatibility was silently accepted");
  }
}

int main()
try
{
  const auto parsed = n::parse_native_manifest_text(R"(format=2
[project]
name="source-compatibility"
cxx-standard="c++20"
[[targets]]
name="library"
kind="static"
sources=["source with space.cpp"]
cxx-standard="c++20"
includes={public=["include"],private=["src"]}
definitions={public=['API_TEXT="$HOME;literal"']}
compile={private={warnings="strict",warnings-as-errors=true,assertions=true}}
system={private=["threads"]}
[[targets.platform-requirements]]
when={os=["windows"]}
system={private=["advapi32"]}
compile={private={msvc-runtime="static"}}
[[targets.source-groups]]
when={os=["windows"]}
sources=["windows.cpp"]
[[targets]]
name="facade"
kind="interface"
uses={interface=["library"]}
)");
  require(parsed.valid(), "source compatibility fixture must parse through Engine");
  const auto &project = *parsed.value;
  const auto result = d::project_native_package_cmake(project, {{"library", "fixture::library"}, {"facade", "fixture::facade"}}, {});
  require(result.targets.find("Windows") != std::string::npos && result.targets.find("windows.cpp") != std::string::npos,
      "conditional sources cannot disappear from external compatibility");
  require(result.targets.find("Threads::Threads") != std::string::npos && result.targets.find("advapi32") != std::string::npos,
      "system requirements must remain explicit");
  require(result.requirements.find("find_dependency(Threads REQUIRED)") != std::string::npos,
      "installed source exports must declare their system target dependencies");
  require(result.targets.find("MSVC_RUNTIME_LIBRARY") != std::string::npos &&
      result.targets.find("MultiThreaded") != std::string::npos && result.targets.find("/MT") == std::string::npos,
      "MSVC runtime must use its CMake property without conflicting raw CRT flags");
  require(result.targets.find("-Werror") != std::string::npos && result.targets.find("/WX") != std::string::npos &&
      result.targets.find("-UNDEBUG") != std::string::npos && result.targets.find("/UNDEBUG") != std::string::npos,
      "compiler dialects must reuse native warning/assertion policy");
  require(result.targets.find("INSTALL_INTERFACE") != std::string::npos && result.targets.find("install(EXPORT") != std::string::npos &&
      result.installedAliases.find("fixture::library") != std::string::npos, "installed compatibility must remain relocatable");
  require(result.targets.find("API_TEXT=\"$HOME;literal\"") != std::string::npos &&
      result.targets.find("string(REPLACE \";\"") != std::string::npos,
      "literal definitions must retain bytes until their escaped property boundary");
  rejects([&] { (void)d::project_native_package_cmake(project, {{"unknown", "fixture::missing"}}, {}); }, "export binding");
  rejects([&] { (void)d::project_native_package_cmake(project, {{"library", "bad)message(FATAL_ERROR"}}, {}); }, "export binding");
  rejects([&] { (void)d::project_native_package_cmake(project, {{"library", "same"}, {"facade", "same"}}, {}); }, "duplicate");
  auto architecture = project;
  architecture.targets.front().sourceGroups.front().architectures = {n::NativeArchitecture::aarch64};
  rejects([&] { (void)d::project_native_package_cmake(architecture, {{"library", "fixture::library"}}, {}); }, "OS-only predicates");
  auto generated = project;
  generated.targets.front().configuredHeaders.push_back({n::UsageVisibility::private_, "config.in", "config.hpp", {}});
  rejects([&] { (void)d::project_native_package_cmake(generated, {{"library", "fixture::library"}}, {}); }, "unsupported compatibility contract");
  auto external = project;
  n::NativeTarget provider;
  provider.name = "provider";
  provider.kind = n::TargetKind::interface_library;
  external.targets.push_back(provider);
  external.targets.front().uses.push_back({n::UsageVisibility::private_, "provider"});
  const auto boundary = d::project_native_package_cmake(external, {{"library", "fixture::library"}}, {}, {{"provider", "OpenSSL::Crypto"}});
  require(boundary.targets.find("if(NOT TARGET OpenSSL::Crypto)") != std::string::npos &&
      boundary.requirements.find("if(NOT TARGET OpenSSL::Crypto)") != std::string::npos &&
      boundary.targets.find("add_library(OpenSSL::Crypto") == std::string::npos,
      "an explicit external provider must be required, not redefined or silently substituted");
  rejects([&] { (void)d::project_native_package_cmake(external, {{"library", "fixture::library"}}, {}, {{"missing", "OpenSSL::Crypto"}}); }, "boundary");
  external.targets.back().includes.push_back({n::UsageVisibility::interface_, {"must-not-disappear"}, false});
  rejects([&] { (void)d::project_native_package_cmake(external, {{"library", "fixture::library"}}, {}, {{"provider", "OpenSSL::Crypto"}}); }, "nonempty");
  std::cout << "Native source compatibility boundaries, policies, conditions, aliases and literal data PASS\n";
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
