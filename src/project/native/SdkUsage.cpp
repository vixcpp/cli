#include <vix/cli/project/native/SdkUsage.hpp>

#include <vix/cli/project/native/CanonicalHash.hpp>
#include <vix/cli/project/native/SdkComponentContract.hpp>
#include <vix/cli/build/ElfDynamicInfo.hpp>
#include <vix/crypto/hash.hpp>
#include <vix/crypto/hex.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <functional>
#include <set>
#include <stdexcept>

#if defined(__linux__)
#include <sys/utsname.h>
#endif

namespace vix::cli::project::native
{
  namespace fs = std::filesystem;
  namespace
  {
    std::string read_file(const fs::path &path)
    {
      std::ifstream input(path, std::ios::binary);
      if (!input)
        throw std::runtime_error("SDK file cannot be read: " + path.string());
      std::string content;
      std::error_code ec;
      const auto size = fs::file_size(path, ec);
      if (!ec && size <= content.max_size())
        content.reserve(static_cast<std::size_t>(size));
      std::array<char, 64 * 1024> buffer{};
      while (input)
      {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        content.append(buffer.data(), static_cast<std::size_t>(input.gcount()));
      }
      if (input.bad() || !input.eof())
        throw std::runtime_error("SDK file could not be read completely: " + path.string());
      return content;
    }

    std::string digest_file(const fs::path &path)
    {
      const auto content = read_file(path);
      std::array<std::uint8_t, 32> digest{};
      if (vix::crypto::sha256(content, digest))
        return vix::crypto::hex_lower(digest);
      return sha256_hex(content);
    }

    fs::path checked_path(const fs::path &prefix, const std::string &relative)
    {
      const fs::path value{relative};
      if (value.empty() || value.is_absolute())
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
  } // namespace

  std::optional<NativeSdkUsage>
  load_native_sdk_usage(const fs::path &prefix,
                        const std::vector<std::string> &requiredComponents,
                        std::string &diagnostic,
                        bool selectAllAvailable)
  {
    try
    {
      const auto absolutePrefix = fs::canonical(prefix);
      const auto metadataPath = absolutePrefix / "share/vix/native-sdk-usage.json";
      const auto source = read_file(metadataPath);
      const auto document = nlohmann::json::parse(source);
      if (document.at("format").get<int>() != 2)
        throw std::runtime_error("unsupported native SDK metadata format");
#if defined(__x86_64__) || defined(_M_X64)
      constexpr const char *hostArchitecture = "x86_64";
#elif defined(__aarch64__) || defined(__arm64__) || defined(_M_ARM64)
      constexpr const char *hostArchitecture = "aarch64";
#else
      constexpr const char *hostArchitecture = "unsupported";
#endif
      if (document.at("architecture").get<std::string>() != hostArchitecture)
        throw std::runtime_error("native SDK architecture does not match the host");
      const auto platform = document.at("platform").get<std::string>();
#if defined(_WIN32)
      if (platform != "Windows")
        throw std::runtime_error("native SDK metadata targets a different platform");
      if (document.at("binary_abi").get<std::string>() != "MSVC")
        throw std::runtime_error("native SDK binary ABI is unsupported");
#elif defined(__APPLE__)
      if (platform != "Darwin")
        throw std::runtime_error("native SDK metadata targets a different platform");
      if (document.at("binary_abi").get<std::string>() != "Mach-O")
        throw std::runtime_error("native SDK binary ABI is unsupported");
#else
      if (platform != "Linux")
        throw std::runtime_error("native SDK metadata targets a different platform");
      if (document.at("binary_abi").get<std::string>() != "ELF")
        throw std::runtime_error("native SDK binary ABI is unsupported");
#endif
#if defined(__linux__)
      struct utsname host{};
      if (uname(&host) != 0 || std::string{host.machine} != hostArchitecture)
        throw std::runtime_error("native SDK architecture does not match the host");
      const auto libraryArchitecture =
          document.at("library_architecture").get<std::string>();
      if (!libraryArchitecture.empty() &&
          libraryArchitecture.rfind(std::string{host.machine} + "-", 0) != 0)
        throw std::runtime_error("native SDK library ABI does not match the host");
#endif
      NativeSdkUsage usage;
      usage.prefix = absolutePrefix;
      usage.distribution = document.at("distribution").get<std::string>();
      const auto standardLibrary = document.at("cxx_standard_library").get<std::string>();
#if defined(_WIN32)
      if (standardLibrary != "msvc")
        throw std::runtime_error("native SDK C++ standard library is unsupported");
#elif defined(__APPLE__)
      if (standardLibrary != "libc++")
        throw std::runtime_error("native SDK C++ standard library is unsupported");
#else
      if (standardLibrary != "libstdc++")
        throw std::runtime_error("native SDK C++ standard library is unsupported");
#endif
      usage.libstdcxxAbi = document.at("libstdcxx_abi").get<std::string>();
#if defined(_WIN32) || defined(__APPLE__)
      if (usage.libstdcxxAbi != "not-applicable")
        throw std::runtime_error("native SDK C++ library ABI is unsupported");
#else
      if (usage.libstdcxxAbi != "0" && usage.libstdcxxAbi != "1")
        throw std::runtime_error("native SDK libstdc++ ABI is unsupported");
#endif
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
        component.definitions = strings(data, "definitions");
        component.compileOptions = strings(data, "compile_options");
        component.requiresComponents = strings(data, "requires");
        component.systemRequirements = strings(data, "system");
        component.managedRequirements = strings(data, "managed");
        component.linkOptions = strings(data, "link_options");
        for (const auto &system : component.systemRequirements)
        {
          bool allowed = system == "Threads::Threads";
#if defined(_WIN32)
          allowed = allowed || system == "ws2_32" || system == "crypt32";
#endif
          if (!allowed)
            throw std::runtime_error("unsupported SDK system requirement: " + system);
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
          if (!entry.at("runtime").is_null() &&
              checked_path(absolutePrefix,
                  entry.at("runtime").get<std::string>()) != library)
            throw std::runtime_error("SDK-managed runtime library is incompatible: " + dependency);
#if defined(__linux__)
          if (!entry.at("runtime").is_null())
          {
            std::string inspectionError;
            const auto dynamic = build::inspect_elf_dynamic(library, inspectionError);
            if (!dynamic || !dynamic->soname)
              throw std::runtime_error("SDK-managed library has no valid ELF SONAME: " +
                                       dependency + ": " + inspectionError);
            const auto &runtimeName = *dynamic->soname;
            if (runtimeName.empty() || runtimeName == "." || runtimeName == ".." ||
                runtimeName.find('/') != std::string::npos ||
                runtimeName.find('\\') != std::string::npos ||
                runtimeName.find(':') != std::string::npos)
              throw std::runtime_error("SDK-managed library has an unsafe ELF SONAME: " + dependency);
            if (entry.contains("runtime_identity") &&
                entry.at("runtime_identity").get<std::string>() != runtimeName)
              throw std::runtime_error("SDK-managed ELF SONAME differs from metadata: " + dependency);
            for (const auto &[other, existing] : usage.managedRuntimeNames)
              if (existing == runtimeName && other != dependency)
                throw std::runtime_error("SDK-managed libraries have conflicting ELF SONAMEs");
            usage.managedRuntimeNames.emplace(dependency, runtimeName);
          }
#endif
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
