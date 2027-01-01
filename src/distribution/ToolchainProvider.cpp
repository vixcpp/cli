#include <vix/cli/distribution/ToolchainProvider.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <algorithm>
#include <set>
#include <array>
#include <fstream>
#include <sstream>
#if defined(__linux__)
#include <unistd.h>
#endif

namespace vix::cli::distribution
{
  Result<LinuxPackageFamily> parse_linux_package_family(std::string_view text)
  {
    const auto reject = [](std::string message) -> Result<LinuxPackageFamily>
    { return {{}, Error{ErrorCode::invalid_value, std::move(message)}}; };
    if (text.size() > 64 * 1024 || text.find('\0') != std::string_view::npos)
      return reject("OS release evidence exceeds its budget or contains invalid data");
    const auto trim = [](std::string_view value) {
      const auto first = value.find_first_not_of(" \t\r");
      return first == std::string_view::npos ? std::string_view{} :
          value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
    };
    std::optional<std::string> id, like;
    while (!text.empty())
    {
      const auto end = text.find('\n'); const auto line = trim(text.substr(0, end));
      text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
      if (line.empty() || line.front() == '#') continue;
      const auto separator = line.find('=');
      if (separator == std::string_view::npos) continue;
      const auto key = trim(line.substr(0, separator));
      if (key != "ID" && key != "ID_LIKE") continue;
      auto value = trim(line.substr(separator + 1));
      if (value.size() >= 2 && (value.front() == '\'' || value.front() == '"') && value.back() == value.front())
        value = value.substr(1, value.size() - 2);
      if (value.empty() || value.size() > 1024 || !std::all_of(value.begin(), value.end(), [](unsigned char byte) {
          return (byte >= 'a' && byte <= 'z') || (byte >= '0' && byte <= '9') || byte == '_' || byte == '-' || byte == '.' || byte == ' '; }))
        return reject("OS release provider identity is malformed");
      auto &field = key == "ID" ? id : like;
      if (field) return reject("OS release evidence repeats a provider identity field");
      field = std::string{value};
    }
    const auto family = [](std::string_view name) -> std::optional<LinuxPackageFamily> {
      if (name == "debian" || name == "ubuntu") return LinuxPackageFamily::debian;
      if (name == "fedora" || name == "rhel" || name == "centos" || name == "rocky" || name == "almalinux") return LinuxPackageFamily::fedora;
      if (name == "arch" || name == "manjaro") return LinuxPackageFamily::arch;
      if (name == "suse" || name == "opensuse" || name == "opensuse-leap" || name == "opensuse-tumbleweed" || name == "sles") return LinuxPackageFamily::suse;
      return std::nullopt;
    };
    if (!id || id->find(' ') != std::string::npos) return reject("OS release evidence lacks a valid distribution identity");
    if (const auto selected = family(*id)) return {*selected, {}};
    std::set<LinuxPackageFamily> inherited;
    std::istringstream words{like.value_or("")}; std::string word;
    while (words >> word) if (const auto selected = family(word)) inherited.insert(*selected);
    if (inherited.size() != 1) return reject("OS release has an unsupported or ambiguous package-manager family");
    return {*inherited.begin(), {}};
  }

  Result<LinuxPackageFamily> observe_linux_package_family()
  {
#if defined(__linux__)
    for (const auto *name : {"/etc/os-release", "/usr/lib/os-release"})
    {
      std::ifstream input(name, std::ios::binary);
      if (!input.is_open()) continue;
      std::array<char, 64 * 1024 + 1> bytes{};
      input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      if (input.bad()) return {{}, Error{ErrorCode::invalid_value, "OS release evidence could not be read"}};
      return parse_linux_package_family(std::string_view{bytes.data(), static_cast<std::size_t>(input.gcount())});
    }
#endif
    return {{}, Error{ErrorCode::invalid_value, "supported Linux OS release evidence is unavailable"}};
  }

  Result<ToolchainProviderPlan> plan_toolchain_provider(const ToolchainProviderRequest &request)
  try
  {
    const auto reject = [](std::string message) -> Result<ToolchainProviderPlan>
    { return {{}, Error{ErrorCode::invalid_value, std::move(message)}}; };
    const auto host = parse_host_platform(request.host.canonical());
    if (!host.valid() || *host.value != request.host)
      return reject("toolchain provider requires a supported, unambiguous host identity");
    if (request.missing.empty() || request.missing.size() > 16)
      return reject("toolchain provider requires a bounded set of observed missing components");
    if (request.workingDirectory.empty() || !request.workingDirectory.is_absolute() ||
        !std::filesystem::is_directory(request.workingDirectory))
      return reject("toolchain provider requires an existing absolute working directory");
    if (request.environment && !request.environment->issue().empty()) return reject(request.environment->issue());
    ToolchainProviderPlan result; result.host = request.host;
    std::set<DevelopmentComponent> components;
    for (const auto component : request.missing)
    {
      switch (component)
      {
      case DevelopmentComponent::c_compiler:
      case DevelopmentComponent::cxx_compiler:
      case DevelopmentComponent::archiver:
      case DevelopmentComponent::platform_sdk:
      case DevelopmentComponent::c_standard_library:
      case DevelopmentComponent::cxx_standard_library: components.insert(component); break;
      default: return reject("unknown missing development component");
      }
    }
    result.components.assign(components.begin(), components.end());
    std::string program;
    std::vector<std::string> arguments;
    if (request.host.operatingSystem == "linux")
    {
      if (!request.linuxFamily) return reject("Linux provisioning requires an observed supported package-manager family");
      std::set<std::string> packages;
      const auto add = [&](DevelopmentComponent component, std::initializer_list<const char *> names) {
        if (components.contains(component)) for (const auto *name : names) packages.insert(name);
      };
      switch (*request.linuxFamily)
      {
      case LinuxPackageFamily::debian:
        result.provider = "linux.apt"; program = "apt-get";
        arguments = {"install", "--no-install-recommends", "--yes"};
        add(DevelopmentComponent::c_compiler, {"gcc", "libc6-dev"});
        add(DevelopmentComponent::cxx_compiler, {"g++"});
        add(DevelopmentComponent::archiver, {"binutils"});
        add(DevelopmentComponent::platform_sdk, {"libc6-dev"}); break;
      case LinuxPackageFamily::fedora:
        result.provider = "linux.dnf"; program = "dnf"; arguments = {"install", "--assumeyes"};
        add(DevelopmentComponent::c_compiler, {"gcc", "glibc-devel"});
        add(DevelopmentComponent::cxx_compiler, {"gcc-c++"});
        add(DevelopmentComponent::archiver, {"binutils"});
        add(DevelopmentComponent::platform_sdk, {"glibc-devel"}); break;
      case LinuxPackageFamily::arch:
        result.provider = "linux.pacman"; program = "pacman"; arguments = {"--sync", "--needed", "--noconfirm"};
        add(DevelopmentComponent::c_compiler, {"gcc"});
        add(DevelopmentComponent::cxx_compiler, {"gcc"});
        add(DevelopmentComponent::archiver, {"binutils"});
        add(DevelopmentComponent::platform_sdk, {"glibc"}); break;
      case LinuxPackageFamily::suse:
        result.provider = "linux.zypper"; program = "zypper";
        arguments = {"--non-interactive", "install", "--no-recommends"};
        add(DevelopmentComponent::c_compiler, {"gcc", "glibc-devel"});
        add(DevelopmentComponent::cxx_compiler, {"gcc-c++"});
        add(DevelopmentComponent::archiver, {"binutils"});
        add(DevelopmentComponent::platform_sdk, {"glibc-devel"}); break;
      default: return reject("unsupported Linux package-manager family");
      }
      if (components.contains(DevelopmentComponent::c_standard_library))
        packages.insert(*request.linuxFamily == LinuxPackageFamily::debian ? "libc6-dev" :
            *request.linuxFamily == LinuxPackageFamily::arch ? "glibc" : "glibc-devel");
      if (components.contains(DevelopmentComponent::cxx_standard_library))
        packages.insert(*request.linuxFamily == LinuxPackageFamily::debian ? "g++" :
            *request.linuxFamily == LinuxPackageFamily::arch ? "gcc" : "gcc-c++");
      arguments.insert(arguments.end(), packages.begin(), packages.end());
      result.requiresPrivileges = true;
    }
    else if (request.host.operatingSystem == "windows")
    {
      if (request.linuxFamily) return reject("a Linux package-manager family cannot configure Windows");
      result.provider = "windows.microsoft-build-tools"; program = "winget";
      // Individual vendor components avoid pulling recommended CMake, IDE,
      // workloads and unrelated toolchains into a native development setup.
      std::string setup = "--wait";
      if (components.contains(DevelopmentComponent::c_compiler) || components.contains(DevelopmentComponent::cxx_compiler) ||
          components.contains(DevelopmentComponent::archiver) || components.contains(DevelopmentComponent::cxx_standard_library))
        setup += request.host.architecture == "aarch64" ? " --add Microsoft.VisualStudio.Component.VC.Tools.ARM64" :
            " --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64";
      if (components.contains(DevelopmentComponent::platform_sdk) || components.contains(DevelopmentComponent::c_standard_library))
        setup += " --add Microsoft.VisualStudio.Component.Windows11SDK.26100";
      arguments = {"install", "--exact", "--id", "Microsoft.VisualStudio.2022.BuildTools", "--source", "winget",
          "--interactive", "--override", std::move(setup)};
      result.vendorInteraction = true; result.requiresPrivileges = true;
    }
    else if (request.host.operatingSystem == "macos")
    {
      if (request.linuxFamily) return reject("a Linux package-manager family cannot configure macOS");
      result.provider = "macos.apple-command-line-tools"; program = "xcode-select";
      arguments = {"--install"}; result.vendorInteraction = true; result.requiresPrivileges = true;
    }
    else return reject("unsupported native toolchain provider host");
    const auto executable = vix::engine::native::resolve_native_executable(program, request.workingDirectory,
        request.environment ? &*request.environment : nullptr);
    if (!executable) return reject("approved toolchain provider is unavailable: " + program);
    result.command.argv = {util::native_path_text(*executable)};
    result.command.argv.insert(result.command.argv.end(), arguments.begin(), arguments.end());
    result.command.workingDirectory = request.workingDirectory;
    if (request.environment) request.environment->apply(result.command);
    return {std::move(result), {}};
  }
  catch (const std::exception &)
  {
    return {{}, Error{ErrorCode::invalid_value, "toolchain provider inputs could not be inspected"}};
  }

  Result<vix::engine::process::Observation> execute_toolchain_provider(const ToolchainProviderPlan &plan,
      ToolchainProviderPermission permission, vix::engine::process::ObservationOptions options)
  try
  {
    using Observation = vix::engine::process::Observation;
    const auto reject = [](std::string message) -> Result<Observation>
    { return {{}, Error{ErrorCode::invalid_value, std::move(message)}}; };
    if (permission != ToolchainProviderPermission::approved && permission != ToolchainProviderPermission::approved_with_elevation)
      return reject("toolchain provider execution requires explicit approval");
    const auto host = detect_host_platform();
    if (!host.valid() || *host.value != plan.host) return reject("toolchain provider can execute only for the observed native host");
    ToolchainProviderRequest request;
    request.host = plan.host; request.missing = plan.components; request.workingDirectory = plan.command.workingDirectory;
    if (!plan.command.inheritEnvironment)
      request.environment = vix::engine::native::NativeToolchainEnvironment{plan.command.environment};
    else if (!plan.command.environment.empty()) return reject("toolchain provider plan has unexpected environment overrides");
    if (plan.provider == "linux.apt") request.linuxFamily = LinuxPackageFamily::debian;
    else if (plan.provider == "linux.dnf") request.linuxFamily = LinuxPackageFamily::fedora;
    else if (plan.provider == "linux.pacman") request.linuxFamily = LinuxPackageFamily::arch;
    else if (plan.provider == "linux.zypper") request.linuxFamily = LinuxPackageFamily::suse;
    const auto current = plan_toolchain_provider(request);
    if (!current.valid() || current.value->catalog != plan.catalog || current.value->provider != plan.provider ||
        current.value->command.argv != plan.command.argv || current.value->components != plan.components ||
        current.value->requiresPrivileges != plan.requiresPrivileges || current.value->vendorInteraction != plan.vendorInteraction)
      return reject("toolchain provider plan changed or no longer matches its approved catalogue policy");
    if (options.stopRequested && options.stopRequested->load())
    {
      Observation cancelled; cancelled.interrupted = true;
      cancelled.errorMessage = "toolchain provisioning was cancelled before provider invocation";
      return {std::move(cancelled), {}};
    }
    auto command = current.value->command;
#if defined(__linux__)
    if (plan.requiresPrivileges && ::geteuid() != 0)
    {
      if (permission != ToolchainProviderPermission::approved_with_elevation)
        return reject("system toolchain provisioning requires separately approved administrator privileges");
      const auto sudo = vix::engine::native::resolve_native_executable("sudo", request.workingDirectory,
          request.environment ? &*request.environment : nullptr);
      if (!sudo) return reject("approved noninteractive privilege elevation is unavailable");
      command.argv.insert(command.argv.begin(), {util::native_path_text(*sudo), "-n", "--"});
    }
#endif
    if (!options.inheritOutput && !options.standardInput) options.standardInput = std::string_view{};
    return {vix::engine::process::observe(command, options), {}};
  }
  catch (const std::exception &)
  {
    return {{}, Error{ErrorCode::invalid_value, "approved toolchain provider could not be invoked"}};
  }
}
