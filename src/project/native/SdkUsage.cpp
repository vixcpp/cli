#include <vix/cli/project/native/SdkUsage.hpp>

#include <vix/cli/project/native/CanonicalHash.hpp>
#include <vix/cli/project/native/SdkComponentContract.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeSdkProject.hpp>
#include <vix/engine/NativeTargetResolution.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeBuildPlanner.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <functional>
#include <initializer_list>
#include <set>
#include <stdexcept>
#include <utility>


namespace vix::cli::project::native
{
  namespace fs = std::filesystem;
  namespace
  {
    std::string path_text(const fs::path &path)
    { const auto bytes = path.u8string(); return {bytes.begin(), bytes.end()}; }

    std::string read_file(const fs::path &path, std::uintmax_t maximum = 2 * 1024 * 1024)
    {
      std::ifstream input(path, std::ios::binary);
      if (!input)
        throw std::runtime_error("SDK file cannot be read: " + path_text(path));
      std::string content;
      std::error_code ec;
      const auto size = fs::file_size(path, ec);
      if (ec || size > maximum) throw std::runtime_error("SDK file exceeds its bounded readable size");
      content.reserve(static_cast<std::size_t>(size));
      std::array<char, 64 * 1024> buffer{};
      while (input)
      {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = static_cast<std::size_t>(input.gcount());
        if (count > maximum - content.size()) throw std::runtime_error("SDK file grew beyond its bounded readable size");
        content.append(buffer.data(), count);
      }
      if (input.bad() || !input.eof())
        throw std::runtime_error("SDK file could not be read completely: " + path_text(path));
      return content;
    }

    std::string digest_file(const fs::path &path)
    {
      const auto digest = vix::engine::sha256_file_bounded(path, 256 * 1024 * 1024);
      if (!digest) throw std::runtime_error("SDK library cannot be read completely within its 256 MiB content budget");
      return *digest;
    }

    fs::path checked_path(const fs::path &prefix, const std::string &relative)
    {
      const fs::path value{std::u8string{relative.begin(), relative.end()}};
      if (value.empty() || value.is_absolute() || value.has_root_name() || value.has_root_directory())
        throw std::runtime_error("SDK metadata path is not relative: " + relative);
      const auto resolved = fs::canonical(prefix / value);
      const auto normalizedPrefix = fs::canonical(prefix);
      const auto rel = resolved.lexically_relative(normalizedPrefix);
      if (rel.empty() || *rel.begin() == "..")
        throw std::runtime_error("SDK metadata path escapes the selected SDK");
      return resolved;
    }

    std::vector<std::string> strings(const nlohmann::json &object,
                                     const char *key)
    {
      return object.at(key).get<std::vector<std::string>>();
    }

    void sdk_keys(const nlohmann::json &object, std::initializer_list<std::string_view> allowed,
        std::string_view context)
    {
      if (!object.is_object()) throw std::runtime_error(std::string{context} + " must be an object");
      for (auto it = object.begin(); it != object.end(); ++it)
        if (std::find(allowed.begin(), allowed.end(), it.key()) == allowed.end())
        {
          std::string field;
          for (const char character : std::string_view{it.key()}.substr(0, 128))
          {
            const auto byte = static_cast<unsigned char>(character);
            field.push_back(byte >= 32 && byte < 127 ? static_cast<char>(byte) : '?');
          }
          throw std::runtime_error(std::string{context} + " has an unsupported field: " + field);
        }
    }
  } // namespace

  std::vector<vix::engine::native::NativeConfigurationInput>
  native_sdk_configuration_inputs(const NativeSdkUsage &usage)
  {
    if (!usage.nativeProject) return {};
    vix::engine::native::NativeConfigurationInput input;
    input.path = usage.prefix / "share/vix/native-sdk-usage.json";
    input.sha256 = usage.fingerprint;
    input.maximumBytes = 2u * 1024u * 1024u;
    return {std::move(input)};
  }

  std::optional<NativeSdkUsage>
  load_native_sdk_usage(const fs::path &prefix,
                        const std::vector<std::string> &requiredComponents,
                        std::string &diagnostic,
                        bool selectAllAvailable,
                        std::optional<vix::engine::native::NativeSourcePlatform> expectedPlatform)
  {
    diagnostic.clear();
    try
    {
      const auto declaredPrefix = fs::absolute(prefix).lexically_normal();
      const auto absolutePrefix = fs::canonical(declaredPrefix);
      const auto metadataPath = absolutePrefix / "share/vix/native-sdk-usage.json";
      const auto source = read_file(metadataPath);
      const auto document = nlohmann::json::parse(source);
      const auto format = document.at("format").get<int>();
      if (format != 2 && format != 3)
        throw std::runtime_error("unsupported native SDK metadata format");
      namespace native = vix::engine::native;
      const auto target = expectedPlatform.value_or(native::native_host_source_platform());
      const auto architecture = native::parse_native_architecture(document.at("architecture").get<std::string>());
      if (!architecture || architecture != target.architecture)
        throw std::runtime_error(expectedPlatform ? "native SDK architecture does not match the selected target" :
            "native SDK architecture does not match the host");
      const auto platformName = document.at("platform").get<std::string>();
      const auto platform = platformName == "Windows" ? std::optional{native::NativeOperatingSystem::windows} :
          platformName == "Darwin" ? std::optional{native::NativeOperatingSystem::macos} :
          platformName == "Linux" ? std::optional{native::NativeOperatingSystem::linux_} :
          platformName == "Android" ? std::optional{native::NativeOperatingSystem::android} :
          platformName == "WASI" ? std::optional{native::NativeOperatingSystem::wasi} : std::nullopt;
      if (!platform || platform != target.operatingSystem)
        throw std::runtime_error("native SDK metadata targets a different platform");
      const auto binaryAbi = document.at("binary_abi").get<std::string>();
      const bool validAbi = *platform == native::NativeOperatingSystem::windows ? binaryAbi == "MSVC" :
          *platform == native::NativeOperatingSystem::macos ? binaryAbi == "Mach-O" :
          *platform == native::NativeOperatingSystem::wasi ? (binaryAbi == "WASM" || binaryAbi == "WebAssembly") : binaryAbi == "ELF";
      if (!validAbi) throw std::runtime_error("native SDK binary ABI is unsupported for the selected target");
      NativeSdkUsage usage;
      usage.prefix = absolutePrefix;
      usage.distribution = document.at("distribution").get<std::string>();
      const auto standardLibrary = document.at("cxx_standard_library").get<std::string>();
      const bool validStandardLibrary = *platform == native::NativeOperatingSystem::windows ?
          (standardLibrary == "msvc" || (format == 3 && standardLibrary == "msvc-stl")) :
          *platform == native::NativeOperatingSystem::linux_ ?
          (standardLibrary == "libstdc++" || (format == 3 && standardLibrary == "libc++")) : standardLibrary == "libc++";
      if (!validStandardLibrary) throw std::runtime_error("native SDK C++ standard library is unsupported for the selected target");
      usage.targetPlatform = {*platform, *architecture};
      usage.compilerTarget = document.value("compiler_target", std::string{});
      usage.cxxStandardLibrary = standardLibrary == "msvc" ? "msvc-stl" : standardLibrary;
      usage.libstdcxxAbi = document.at("libstdcxx_abi").get<std::string>();
      if (standardLibrary == "libstdc++" ? (usage.libstdcxxAbi != "0" && usage.libstdcxxAbi != "1") : usage.libstdcxxAbi != "not-applicable")
        throw std::runtime_error("native SDK C++ library ABI is unsupported");
      if (usage.distribution.size() != 40 ||
          !std::all_of(usage.distribution.begin(), usage.distribution.end(),
                       [](char c) { return (c >= '0' && c <= '9') ||
                                            (c >= 'a' && c <= 'f'); }))
        throw std::runtime_error("native SDK distribution identity is malformed");
      const auto sdkCompiler = document.at("compiler_id").get<std::string>();
      if ((sdkCompiler != "GNU" && sdkCompiler != "Clang" &&
           sdkCompiler != "AppleClang" && sdkCompiler != "MSVC") ||
          document.at("compiler_version").get<std::string>().empty())
        throw std::runtime_error("native SDK compiler identity is unsupported");
      if (format == 3)
      {
        sdk_keys(document, {"format", "distribution", "platform", "architecture", "compiler_id", "compiler_version",
            "compiler_target", "binary_abi", "library_architecture", "cxx_standard_library", "libstdcxx_abi",
            "native_project_sha256", "artifact_sha256", "components"}, "native SDK metadata");
        const auto &components = document.at("components");
        if (!components.is_object() || components.empty() || components.size() > 256)
          throw std::runtime_error("native SDK metadata requires bounded explicit components");
        std::map<std::string, std::string> exports;
        for (auto it = components.begin(); it != components.end(); ++it)
        {
          const auto *contract = find_sdk_component(it.key());
          sdk_keys(it.value(), {"target", "status", "cmake_target", "cmake_component"}, "native SDK component");
          const auto status = it.value().at("status").get<std::string>();
          if (!contract || it.value().at("cmake_target").get<std::string>() != contract->cmakeTarget ||
              it.value().at("cmake_component").get<std::string>() != contract->cmakeComponent ||
              (status != "stable" && status != "integrated" && status != "experimental"))
            throw std::runtime_error("native SDK component identity is incompatible");
          exports.emplace(it.key(), it.value().at("target").get<std::string>());
        }
        for (const auto &name : requiredComponents)
          if (!exports.contains(name)) throw std::runtime_error("selected SDK does not provide component " + name);
        if (!document.at("artifact_sha256").is_object())
          throw std::runtime_error("native SDK artifact identities must be an object");
        const auto artifacts = document.at("artifact_sha256").get<std::map<std::string, std::string>>();
        auto loaded = native::load_native_sdk_project(declaredPrefix, std::move(exports), artifacts, nullptr);
        if (!loaded.valid())
          throw std::runtime_error(loaded.issues.empty() ? "native SDK project could not be loaded" : loaded.issues.front());
        if (loaded.value->manifest_identity() != document.at("native_project_sha256").get<std::string>())
          throw std::runtime_error("native SDK project differs from its expected SHA-256");
        if (loaded.value->source_root() != absolutePrefix)
          throw std::runtime_error("native SDK source locator changed while loading metadata");
        if (loaded.value->has_binary_libraries() && artifacts.empty())
          throw std::runtime_error("compiled native SDK metadata requires artifact SHA-256 identities");
        const auto sdkPlatform = usage.compilerTarget.empty() ? usage.targetPlatform :
            native::native_source_platform_from_compiler_target(usage.compilerTarget);
        if (sdkPlatform.operatingSystem != usage.targetPlatform.operatingSystem ||
            sdkPlatform.architecture != usage.targetPlatform.architecture)
          throw std::runtime_error("native SDK compiler target contradicts its platform metadata");
        std::vector<std::string> roots;
        for (const auto &name : requiredComponents) roots.push_back(loaded.value->exports().at(name));
        if (selectAllAvailable)
          for (const auto &[name, selected] : loaded.value->exports()) { (void)name; roots.push_back(selected); }
        const auto closure = native::resolve_target_closure(loaded.value->project().targets, roots, false);
        if (!closure.valid()) throw std::runtime_error(closure.issues.front());
        std::map<fs::path, std::string> verified;
        const auto verify = [&](const std::string &file) {
          const auto expected = artifacts.find(file);
          if (expected == artifacts.end()) throw std::runtime_error("selected SDK artifact lacks its expected SHA-256");
          const auto physical = checked_path(absolutePrefix, file);
          auto digest = verified.find(physical);
          if (digest == verified.end()) digest = verified.emplace(physical, digest_file(physical)).first;
          if (digest->second != expected->second) throw std::runtime_error("native SDK artifact differs from its expected SHA-256");
        };
        for (const auto &declared : loaded.value->project().targets)
        {
          if (!closure.selected.contains(declared.name) || !native::native_target_is_imported(declared)) continue;
          auto selected = native::select_native_artifact(declared, sdkPlatform);
          if (!selected.valid()) throw std::runtime_error(selected.issues.front());
          if (!selected.target->artifact) throw std::runtime_error("selected SDK import has no artifact");
          verify(*selected.target->artifact);
          if (selected.target->runtime && selected.target->runtime->file) verify(*selected.target->runtime->file);
        }
        usage.prefix = declaredPrefix;
        usage.nativeProject = std::move(loaded.value);
        // The immutable metadata already contains the expected identities.
        // Selection must not change the global SDK identity between consumers.
        usage.fingerprint = sha256_hex(source);
        return usage;
      }
      const auto &components = document.at("components");
      const auto &managed = document.at("managed");
      if (!components.is_object() || !managed.is_object())
        throw std::runtime_error("native SDK component metadata is malformed");
      for (auto it = components.begin(); it != components.end(); ++it)
      {
        const auto *contract = find_sdk_component(it.key());
        const auto status = it.value().at("status").get<std::string>();
        // Integration status describes SDK membership; legacy experimental
        // metadata remains readable for already installed distributions.
        if (!contract || it.value().at("cmake_target").get<std::string>() !=
                             contract->cmakeTarget ||
            it.value().at("cmake_component").get<std::string>() !=
                             contract->cmakeComponent ||
            (status != "stable" && status != "integrated" &&
             status != "experimental"))
          throw std::runtime_error("native SDK component identity is incompatible: " + it.key());
        for (const auto &required : strings(it.value(), "requires"))
          if (!components.contains(required))
            throw std::runtime_error("SDK component dependency is missing: " + it.key() + " -> " + required);
      }
      std::set<std::string> closure, visiting;
      std::function<void(const std::string &)> select = [&](const std::string &name)
      {
        if (closure.contains(name))
          return;
        if (!components.contains(name))
          throw std::runtime_error("selected SDK does not provide component " + name);
        if (!visiting.insert(name).second)
          throw std::runtime_error("SDK component dependency cycle at " + name);
        for (const auto &required : strings(components.at(name), "requires"))
          select(required);
        visiting.erase(name);
        closure.insert(name);
      };
      for (const auto &name : requiredComponents)
        select(name);
      if (selectAllAvailable)
        for (auto it = components.begin(); it != components.end(); ++it)
          select(it.key());

      std::string fingerprint = source;
      const auto readRuntime = [&](const nlohmann::json &data, const fs::path &library,
          const std::string &libraryDigest, bool shared) -> std::optional<native::NativeSdkRuntime> {
        const bool declared = data.contains("runtime") && !data.at("runtime").is_null();
        if (!declared && !shared) return std::nullopt;
        const bool windows = *platform == native::NativeOperatingSystem::windows;
        if (windows && !declared) throw std::runtime_error("Windows shared SDK component requires its runtime DLL locator");
        const auto file = declared ? checked_path(absolutePrefix, data.at("runtime").get<std::string>()) : library;
        const auto digest = digest_file(file);
        const auto expected = file == library ? libraryDigest : data.value("runtime_sha256", std::string{});
        if (digest != expected) throw std::runtime_error("SDK runtime image changed or lacks its expected SHA-256");
        std::string issue;
        const auto image = native::inspect_native_runtime(file, usage.targetPlatform, issue);
        if (!image || !image->sharedLibrary) throw std::runtime_error("SDK shared runtime image is incompatible: " + issue);
        std::string name = windows ? path_text(file.filename()) : image->name.value_or(std::string{});
        if (*platform == native::NativeOperatingSystem::macos)
          for (const auto *origin : {"@rpath/", "@loader_path/"})
            if (name.starts_with(origin)) { name.erase(0, std::char_traits<char>::length(origin)); break; }
        if (name.empty() || name == "." || name == ".." || name.size() > 255 || name.find_first_of("/\\:") != name.npos ||
            std::any_of(name.begin(), name.end(), [](unsigned char byte) { return byte < 32 || byte == 127; }))
          throw std::runtime_error("SDK runtime has no safe relocatable loader identity");
        if (data.contains("runtime_identity") && !data.at("runtime_identity").is_null() &&
            data.at("runtime_identity").get<std::string>() != name)
          throw std::runtime_error("SDK runtime loader identity differs from metadata");
        fingerprint += digest;
        return native::NativeSdkRuntime{file, name, digest};
      };
      for (const auto &name : closure)
      {
        const auto &data = components.at(name);
        NativeSdkComponent component;
        component.name = name;
        component.kind = data.at("kind").get<std::string>();
        if (component.kind != "interface" && component.kind != "static" &&
            component.kind != "shared")
          throw std::runtime_error("unsupported SDK component kind: " + name);
        for (const auto &include : strings(data, "includes"))
          component.includes.push_back(checked_path(absolutePrefix, include));
        if (!data.at("library").is_null())
        {
          component.library = checked_path(absolutePrefix,
              data.at("library").get<std::string>());
          const auto digest = digest_file(component.library);
          if (digest != data.at("library_sha256").get<std::string>())
            throw std::runtime_error("SDK component library changed: " + name);
          fingerprint += digest;
        }
        else if (component.kind != "interface")
          throw std::runtime_error("SDK compiled component has no library: " + name);
        if (component.kind == "shared")
          component.runtime = readRuntime(data, component.library, data.at("library_sha256").get<std::string>(), true);
        component.definitions = strings(data, "definitions");
        component.compileOptions = strings(data, "compile_options");
        component.requiresComponents = strings(data, "requires");
        component.systemRequirements = strings(data, "system");
        component.managedRequirements = strings(data, "managed");
        component.linkOptions = strings(data, "link_options");
        for (const auto &system : component.systemRequirements)
        {
          if (const auto issue = native::native_sdk_system_requirement_issue(system, *platform,
                  *platform == native::NativeOperatingSystem::windows); !issue.empty())
            throw std::runtime_error("unsupported SDK system requirement: " + system + ": " + issue);
        }
        for (const auto &dependency : component.managedRequirements)
        {
          if (usage.managedLibraries.contains(dependency))
            continue;
          if (!managed.contains(dependency) ||
              (dependency != "OpenSSL::SSL" && dependency != "OpenSSL::Crypto"))
            throw std::runtime_error("SDK-managed library is unavailable: " + dependency);
          const auto &entry = managed.at(dependency);
          const fs::path library = checked_path(absolutePrefix,
              entry.at("library").get<std::string>());
          const auto digest = digest_file(library);
          if (digest != entry.at("sha256").get<std::string>())
            throw std::runtime_error("SDK-managed library changed: " + dependency);
          if (const auto runtime = readRuntime(entry, library, digest, false))
          {
            usage.managedRuntimes.emplace(dependency, *runtime);
            usage.managedRuntimeNames.emplace(dependency, runtime->name);
          }
          usage.managedLibraries.emplace(dependency, library);
          usage.managedLibraryDigests.emplace(dependency, digest);
          fingerprint += digest;
        }
        usage.components.emplace(name, std::move(component));
      }
      usage.fingerprint = sha256_hex(fingerprint);
      return usage;
    }
    catch (const std::exception &error)
    {
      diagnostic = error.what();
      return std::nullopt;
    }
  }
} // namespace vix::cli::project::native
