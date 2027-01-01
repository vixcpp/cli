#include <vix/cli/distribution/ToolchainProvider.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/cli/util/ToolchainProviderConsent.hpp>
#include <sstream>
#include <tuple>
#include "DistributionTestDirectory.hpp"
#include <algorithm>
#include <atomic>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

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
  if (vix::engine::native::native_environment_value(nullptr, "VIX_PROVIDER_TEST_CHILD") == "1")
  {
    const auto marker = vix::engine::native::native_environment_value(nullptr, "VIX_PROVIDER_TEST_MARKER");
    require(marker.has_value(), "provider fixture child has no marker");
    std::ofstream file{vix::cli::util::native_path_from_text(*marker)}; file << "fixture only"; file.close();
    require(file.good(), "provider fixture marker could not be written");
    std::cout << "controlled provider fixture\n";
    if (vix::engine::native::native_environment_value(nullptr, "VIX_PROVIDER_TEST_WAIT") == "1")
      std::this_thread::sleep_for(std::chrono::seconds{30});
    if (vix::engine::native::native_environment_value(nullptr, "VIX_PROVIDER_TEST_SUCCESS") == "1") return 0;
    return 23;
  }
  require(argc == 1, "invalid provider test arguments");
  for (const auto &[evidence, family] : std::vector<std::pair<std::string, d::LinuxPackageFamily>>{
      {"ID=ubuntu\nID_LIKE=debian\n", d::LinuxPackageFamily::debian},
      {"NAME=ignored\nID=rocky\nID_LIKE=\"rhel centos fedora\"\n", d::LinuxPackageFamily::fedora},
      {"ID=custom\nID_LIKE=\"arch\"\r\n", d::LinuxPackageFamily::arch},
      {"ID='opensuse-tumbleweed'\n", d::LinuxPackageFamily::suse}})
  {
    const auto observed = d::parse_linux_package_family(evidence);
    require(observed.valid() && *observed.value == family, "OS release family was not interpreted deterministically");
  }
  for (const auto &evidence : std::vector<std::string>{"", "ID=unknown\n", "ID=unknown\nID_LIKE=\"debian fedora\"\n",
      "ID=debian\nID=fedora\n", "ID=\"$(run-arbitrary-command)\"\n", "ID=\"ubuntu\n",
      std::string(64 * 1024 + 1, 'x'), std::string{"ID=ubuntu\0", 10}})
    require(!d::parse_linux_package_family(evidence).valid(), "unsupported or executable OS release data was accepted");
  vix::cli::tests::DistributionTestDirectory fixture{"toolchain-provider"};
  const auto tools = fixture.root / "provider tools é"; fs::create_directory(tools);
  const auto self = fs::absolute(vix::cli::util::native_path_from_text(argv[0]));
  for (const auto *name : {"apt-get", "dnf", "pacman", "zypper", "winget", "xcode-select", "sudo"})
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
  for (const auto &[answers, interactive, approved] : std::vector<std::tuple<std::string, bool, bool>>{
      {"y\ny\n", true, true}, {"yes\nYES\n", true, true}, {"n\n", true, false},
      {"y\nn\n", true, false}, {"y\n", true, false}, {"y\ny\n", false, false},
      {std::string(128, 'y') + "\ny\n", true, false}})
  {
    std::istringstream input{answers}; std::ostringstream output;
    const auto permission = vix::cli::util::request_toolchain_provider_consent(*plan.value, input, output, interactive);
    require((permission == d::ToolchainProviderPermission::approved_with_elevation) == approved,
        "provider approval ignored refusal, privilege consent, terminal state or input limits");
    require(interactive || output.str().empty(), "noninteractive provisioning attempted to prompt");
  }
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
  const auto native = d::detect_host_platform(); require(native.valid(), "cannot observe provider invocation host");
  request.host = *native.value; request.workingDirectory = fixture.root;
  request.linuxFamily = request.host.operatingSystem == "linux" ? std::optional{d::LinuxPackageFamily::debian} : std::nullopt;
#ifdef _WIN32
  constexpr const char *pathSeparator = ";";
#else
  constexpr const char *pathSeparator = ":";
#endif
  request.environment->variables.front().second = vix::cli::util::native_path_text(tools) + pathSeparator +
      vix::cli::util::native_path_text(self.parent_path());
  const auto marker = fixture.root / "provider-executed";
  request.environment->variables.emplace_back("VIX_PROVIDER_TEST_CHILD", "1");
  request.environment->variables.emplace_back("VIX_PROVIDER_TEST_MARKER", vix::cli::util::native_path_text(marker));
  plan = d::plan_toolchain_provider(request); require(plan.valid(), "cannot prepare controlled native provider invocation");
  auto execution = d::execute_toolchain_provider(*plan.value, d::ToolchainProviderPermission::denied);
  require(!execution.valid() && !fs::exists(marker), "provider ran without approval");
  auto changed = *plan.value; changed.command.argv.push_back("unapproved-change");
  execution = d::execute_toolchain_provider(changed, d::ToolchainProviderPermission::approved_with_elevation);
  require(!execution.valid() && !fs::exists(marker), "changed provider arguments were executed");
  std::atomic<bool> cancelled{true}; vix::engine::process::ObservationOptions options;
  options.stopRequested = &cancelled;
  execution = d::execute_toolchain_provider(*plan.value, d::ToolchainProviderPermission::approved_with_elevation, options);
  require(execution.valid() && execution.value->interrupted && !execution.value->started && !fs::exists(marker),
      "pre-cancelled provisioning invoked a provider");
  options.stopRequested = nullptr; options.timeout = std::chrono::seconds{10};
  execution = d::execute_toolchain_provider(*plan.value, d::ToolchainProviderPermission::approved_with_elevation, options);
  require(execution.valid() && execution.value->started && execution.value->exitCode == 23 && fs::exists(marker),
      "controlled provider failure was lost or incorrectly certified as successful provisioning");
  fs::remove(marker);
  request.environment->variables.emplace_back("VIX_PROVIDER_TEST_WAIT", "1");
  plan = d::plan_toolchain_provider(request); require(plan.valid(), "cannot prepare waiting provider fixture");
  cancelled.store(false); options.stopRequested = &cancelled; options.timeout = std::chrono::seconds{5};
  {
    std::jthread interrupter{[&] {
      for (unsigned attempt = 0; attempt < 200 && !fs::exists(marker); ++attempt)
        std::this_thread::sleep_for(std::chrono::milliseconds{10});
      cancelled.store(true);
    }};
    execution = d::execute_toolchain_provider(*plan.value, d::ToolchainProviderPermission::approved_with_elevation, options);
  }
  require(execution.valid() && execution.value->started && execution.value->interrupted && fs::exists(marker),
      "active provider cancellation did not preserve process evidence");
  fs::remove(marker); options.stopRequested = nullptr; options.timeout = std::chrono::seconds{1};
  execution = d::execute_toolchain_provider(*plan.value, d::ToolchainProviderPermission::approved_with_elevation, options);
  require(execution.valid() && execution.value->started && execution.value->timedOut && fs::exists(marker),
      "provider time limit was not observed");
  fs::remove(marker); request.environment->variables.pop_back();
  request.environment->variables.emplace_back("VIX_PROVIDER_TEST_SUCCESS", "1");
  plan = d::plan_toolchain_provider(request); require(plan.valid(), "provider could not resume after interruption");
  execution = d::execute_toolchain_provider(*plan.value, d::ToolchainProviderPermission::approved_with_elevation, options);
  require(execution.valid() && execution.value->started && execution.value->exitCode == 0 && !execution.value->interrupted &&
      !execution.value->timedOut && fs::exists(marker), "provider retry reused a stale failure or cancellation");
  require(!vix::engine::native::native_environment_value(nullptr, "VIX_PROVIDER_TEST_CHILD"), "provider mutated its parent environment");
  std::cout << "Approved provider plans, approval, cancellation, timeout, failure and retry: PASS\n";
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
