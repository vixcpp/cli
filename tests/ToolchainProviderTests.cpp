#include <vix/cli/distribution/ToolchainProvider.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include "DistributionTestDirectory.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace d = vix::cli::distribution;
namespace fs = std::filesystem;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
}

int main(int argc, char **argv)
try
{
  require(argc == 1, "invalid provider test arguments");
  vix::cli::tests::DistributionTestDirectory fixture{"toolchain-provider"};
  const auto tools = fixture.root / "provider tools é"; fs::create_directory(tools);
  const auto self = fs::absolute(vix::cli::util::native_path_from_text(argv[0]));
  for (const auto *name : {"apt-get", "dnf", "pacman", "zypper", "winget", "xcode-select"})
  {
    fs::path output = tools / name;
#ifdef _WIN32
    output += ".exe";
#endif
    fs::copy_file(self, output);
    fs::permissions(output, fs::perms::owner_exec, fs::perm_options::add);
  }
  d::ToolchainProviderRequest request;
  request.workingDirectory = fixture.root;
  request.host = *d::parse_host_platform("x86_64-linux-gnu").value;
  request.linuxFamily = d::LinuxPackageFamily::debian;
  request.missing = {d::DevelopmentComponent::cxx_compiler, d::DevelopmentComponent::c_compiler,
      d::DevelopmentComponent::cxx_compiler, d::DevelopmentComponent::archiver};
  request.environment = vix::engine::native::NativeToolchainEnvironment{{
      {"PATH", vix::cli::util::native_path_text(tools)}, {"PATHEXT", ".EXE"}}};
  auto plan = d::plan_toolchain_provider(request);
  require(plan.valid(), "available approved APT provider was not resolved");
  require(plan.value->provider == "linux.apt" && plan.value->components.size() == 3 &&
      plan.value->requiresPrivileges && !plan.value->vendorInteraction, "APT provider policy differs");
  const std::vector<std::string> expected{"install", "--no-install-recommends", "--yes", "binutils", "g++", "gcc", "libc6-dev"};
  require(std::vector<std::string>{plan.value->command.argv.begin() + 1, plan.value->command.argv.end()} == expected,
      "APT arguments changed, lost order or duplicated packages");
  require(!plan.value->command.inheritEnvironment && plan.value->command.workingDirectory == fixture.root,
      "provider plan lost its explicit environment/working directory");
  request.missing = {d::DevelopmentComponent::c_standard_library, d::DevelopmentComponent::cxx_standard_library};
  plan = d::plan_toolchain_provider(request);
  require(plan.valid() && std::vector<std::string>{plan.value->command.argv.begin() + 4, plan.value->command.argv.end()} ==
      std::vector<std::string>{"g++", "libc6-dev"}, "standard-library components were confused with compiler executable presence");
  request.missing = {d::DevelopmentComponent::cxx_compiler, d::DevelopmentComponent::c_compiler, d::DevelopmentComponent::archiver};
  for (const auto family : {d::LinuxPackageFamily::fedora, d::LinuxPackageFamily::arch, d::LinuxPackageFamily::suse})
  { request.linuxFamily = family; require(d::plan_toolchain_provider(request).valid(), "supported Linux provider mapping failed"); }
  request.linuxFamily.reset(); require(!d::plan_toolchain_provider(request).valid(), "Linux provider family was guessed");
  request.host = *d::parse_host_platform("x86_64-windows-msvc").value;
  request.missing.push_back(d::DevelopmentComponent::platform_sdk);
  plan = d::plan_toolchain_provider(request); require(plan.valid(), "Microsoft Build Tools plan failed");
  require(plan.value->vendorInteraction && plan.value->requiresPrivileges &&
      std::find(plan.value->command.argv.begin(), plan.value->command.argv.end(), "--interactive") != plan.value->command.argv.end(),
      "Microsoft licence/privilege interaction was bypassed");
  require(plan.value->command.argv.back() == "--wait --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 --add Microsoft.VisualStudio.Component.Windows11SDK.26100",
      "vendor override was not preserved as a single literal argument");
  request.host = *d::parse_host_platform("aarch64-windows-msvc").value;
  plan = d::plan_toolchain_provider(request); require(plan.valid(), "ARM64 Build Tools plan failed");
  require(plan.value->command.argv.back().find("Microsoft.VisualStudio.Component.VC.Tools.ARM64") != std::string::npos,
      "native ARM64 tools were omitted");
  for (const auto *host : {"x86_64-macos", "aarch64-macos"})
  {
    request.host = *d::parse_host_platform(host).value; plan = d::plan_toolchain_provider(request);
    require(plan.valid() && plan.value->command.argv.size() == 2 && plan.value->command.argv.back() == "--install" &&
        plan.value->vendorInteraction, "Apple Command Line Tools plan differs");
  }
  request.linuxFamily = d::LinuxPackageFamily::debian;
  require(!d::plan_toolchain_provider(request).valid(), "contradictory provider family was accepted");
  request.linuxFamily.reset(); request.missing.clear();
  require(!d::plan_toolchain_provider(request).valid(), "provider was proposed without missing components");
  request.missing = {static_cast<d::DevelopmentComponent>(99)};
  require(!d::plan_toolchain_provider(request).valid(), "unknown missing component was accepted");
  request.missing = {d::DevelopmentComponent::platform_sdk};
  request.environment->variables.front().second = vix::cli::util::native_path_text(fixture.root / "absent-tools");
  require(!d::plan_toolchain_provider(request).valid(), "missing vendor program was ignored");
  request.workingDirectory = "relative";
  require(!d::plan_toolchain_provider(request).valid(), "ambiguous provider working directory was accepted");
  require(std::distance(fs::directory_iterator(fixture.root), fs::directory_iterator{}) == 1,
      "data-only planning unexpectedly created execution state");
  std::cout << "Approved provider plans, literal arguments, missing-component policy and no execution: PASS\n";
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
