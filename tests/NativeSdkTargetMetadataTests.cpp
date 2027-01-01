#include <vix/cli/project/native/SdkUsage.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/NativeSdkProject.hpp>
#include <vix/engine/NativeBuildPlanner.hpp>
#include <nlohmann/json.hpp>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace
{
  unsigned checks = 0;
  void require(bool value, const std::string &message) { ++checks; if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix-sdk-target-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + '-' + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim isolated SDK metadata fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &file, std::string_view bytes)
  { std::ofstream output(file, std::ios::binary); output << bytes; output.close(); require(output.good(), "cannot write SDK metadata fixture"); }

  void native_project_metadata(const fs::path &prefix, nlohmann::json document)
  {
    const auto path = prefix / "share/vix/native-sdk-usage.json";
    const std::string project = "format=2\n[project]\nname='native-sdk'\ncxx-standard='c++20'\n"
        "[[targets]]\nname='standard'\nkind='interface'\nincludes={interface=['include']}\n";
    write(prefix / "vix.toml", project);
    using Json = nlohmann::json;
    document["format"] = 3; document.erase("managed");
    document["components"] = {{"Standard", {{"target", "standard"}, {"status", "stable"},
        {"cmake_target", "vix::vix_standard"}, {"cmake_component", "Standard"}}}};
    document["native_project_sha256"] = vix::engine::sha256_hex(project);
    document["artifact_sha256"] = Json::object();
    write(path, document.dump());
    std::string issue;
    const auto sdkPlatform = n::native_source_platform_from_compiler_target(document.at("compiler_target").get<std::string>());
    const auto load = [&](const std::vector<std::string> &required, bool all = false) {
      return vix::cli::project::native::load_native_sdk_usage(prefix, required, issue, all, sdkPlatform);
    };
    auto loaded = load({"Standard"});
    require(loaded && issue.empty() && loaded->nativeProject && loaded->components.empty() &&
        loaded->nativeProject->exports().at("Standard") == "standard",
        "native SDK metadata did not use the common imported project: " + issue);
    const auto fingerprint = loaded->fingerprint;
#if !defined(_WIN32)
    const auto alias = prefix.parent_path() / "selected SDK alias";
    fs::create_directory_symlink(prefix, alias);
    const auto aliased = vix::cli::project::native::load_native_sdk_usage(alias, {"Standard"}, issue, false, sdkPlatform);
    require(aliased && aliased->prefix == alias && aliased->nativeProject &&
        aliased->nativeProject->declared_root() == alias && aliased->nativeProject->source_root() == fs::canonical(prefix),
        "SDK provider discarded its declared alias and could not detect later locator changes");
    fs::remove(alias);
#endif
    const auto all = load({}, true);
    require(all && all->fingerprint == fingerprint, "SDK component selection changed the immutable metadata identity");
    const auto inputs = vix::cli::project::native::native_sdk_configuration_inputs(*loaded);
    require(inputs.size() == 1 && inputs.front().path == fs::canonical(prefix) / "share/vix/native-sdk-usage.json" &&
        inputs.front().sha256 == vix::engine::sha256_hex(document.dump()) && inputs.front().maximumBytes == 2u * 1024u * 1024u,
        "native SDK provider metadata was not bound to Engine configuration inputs");
    require(!load({"Files"}) &&
        issue.find("does not provide component Files") != std::string::npos,
        "native SDK metadata accepted an absent component");
    auto unknown = document; unknown["unexpected"] = true; write(path, unknown.dump());
    require(!load({"Standard"}) &&
        issue.find("unsupported field: unexpected") != std::string::npos, "unknown SDK metadata field was ignored");
    auto redundant = document; redundant["components"]["Standard"]["includes"] = Json::array({"include"});
    write(path, redundant.dump());
    require(!load({"Standard"}) &&
        issue.find("unsupported field: includes") != std::string::npos,
        "SDK metadata admitted a competing copy of native compile requirements");
    write(path, document.dump()); write(prefix / "vix.toml", project + "# changed\n");
    require(!load({"Standard"}) &&
        issue.find("expected SHA-256") != std::string::npos, "SDK native project content was not checked");
    write(prefix / "vix.toml", project);
    auto incompatible = document; incompatible["components"]["Standard"]["target"] = "absent";
    write(path, incompatible.dump());
    require(!load({"Standard"}) &&
        issue.find("unknown local target") != std::string::npos, "SDK native target mapping was not validated");
    write(path, document.dump());
  }
}
int main()
{
  try
  {
    Root root;
    const auto prefix = root.path / fs::path{u8"SDK space \u00e9"};
    fs::create_directories(prefix / "include"); fs::create_directories(prefix / "share/vix");
    const auto metadata = prefix / "share/vix/native-sdk-usage.json";
    struct Case { const char *platform; const char *architecture; const char *triple; const char *abi; const char *library; };
    nlohmann::json hostDocument;
    for (const auto &test : {
        Case{"Linux", "x86_64", "x86_64-pc-linux-gnu", "ELF", "libstdc++"},
        Case{"Windows", "x86_64", "x86_64-pc-windows-msvc", "MSVC", "msvc"},
        Case{"Darwin", "aarch64", "arm64-apple-macos11.0", "Mach-O", "libc++"},
        Case{"Android", "aarch64", "aarch64-none-linux-android21", "ELF", "libc++"},
        Case{"WASI", "wasm32", "wasm32-wasi", "WASM", "libc++"}})
    {
      using Json = nlohmann::json;
      Json component{{"status", "integrated"}, {"cmake_target", "vix::vix_standard"}, {"cmake_component", "Standard"},
          {"kind", "interface"}, {"library", nullptr}, {"library_sha256", nullptr}, {"includes", Json::array({"include"})}};
      for (const auto *key : {"definitions", "compile_options", "requires", "system", "managed", "link_options"}) component[key] = Json::array();
      Json document{{"format", 2}, {"distribution", std::string(40, 'a')}, {"platform", test.platform}, {"architecture", test.architecture},
          {"compiler_id", std::string_view{test.platform} == "Windows" ? "MSVC" : "Clang"}, {"compiler_version", "fixture"},
          {"compiler_target", test.triple}, {"binary_abi", test.abi}, {"library_architecture", ""},
          {"cxx_standard_library", test.library}, {"libstdcxx_abi", std::string_view{test.library} == "libstdc++" ? "1" : "not-applicable"},
          {"components", {{"Standard", component}}}, {"managed", Json::object()}};
      if (std::string_view{test.platform} == "Linux") hostDocument = document;
      write(metadata, document.dump());
      const auto target = n::native_source_platform_from_compiler_target(test.triple);
      std::string issue{"stale caller issue"};
      const auto usage = vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, target);
      require(usage && issue.empty() && usage->targetPlatform.operatingSystem == target.operatingSystem &&
          usage->targetPlatform.architecture == target.architecture && usage->compilerTarget == test.triple,
          "SDK provider lost explicit target facts or retained a stale error");
      // Preserve the retired export-classifier cases at the real metadata
      // boundary. These are data-only provider fixtures, not ABI or runtime
      // qualifications of the named platforms or third-party libraries.
      auto dependencies = document;
      auto files = component;
      files["cmake_target"] = "vix::vix_files"; files["cmake_component"] = "Files";
      files["requires"] = Json::array({"Standard"});
      dependencies["components"]["Files"] = files;
      write(metadata, dependencies.dump());
      const auto dependent = vix::cli::project::native::load_native_sdk_usage(prefix, {"Files"}, issue, false, target);
      require(dependent && dependent->components.contains("Standard") &&
          dependent->components.at("Files").requiresComponents == std::vector<std::string>{"Standard"},
          "SDK component requirements lost their transitive semantic classification");
      const auto managedPath = prefix / "managed-library-fixture.a";
      write(managedPath, "nonexecuted managed library content identity fixture\n");
      const auto managedDigest = vix::engine::sha256_file(managedPath);
      require(managedDigest.has_value(), "managed provider fixture digest is unavailable");
      for (const auto provider : {"OpenSSL::SSL", "OpenSSL::Crypto"})
      {
        auto provided = document;
        provided["components"]["Standard"]["managed"] = Json::array({provider});
        provided["managed"][provider] = {{"library", "managed-library-fixture.a"},
            {"sha256", *managedDigest}};
        write(metadata, provided.dump());
        const auto managed = vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, target);
        require(managed && managed->managedLibraries.contains(provider), "SDK managed provider classification lost verified bytes");
      }
      n::NativeToolchainIdentity tool; tool.compilerTarget = test.triple; tool.cxxStandardLibrary = std::string_view{test.library} == "msvc" ? "msvc-stl" : test.library;
      require(n::native_sdk_target_issue(*usage, target, &tool).empty(), "SDK provider and Engine disagree on the shared target contract");
      auto capabilities = document;
      auto &systems = capabilities["components"]["Standard"]["system"];
      systems = Json::array({"math"});
      if (std::string_view{test.platform} != "WASI")
      { systems.push_back("threads"); systems.push_back("Threads::Threads"); }
      if (std::string_view{test.platform} == "Windows")
      { systems.push_back("user32"); systems.push_back("gdi32"); systems.push_back("ws2_32"); systems.push_back("crypt32"); }
      else if (std::string_view{test.platform} != "WASI") systems.push_back("dynamic-loader");
      if (std::string_view{test.platform} == "Darwin") systems.push_back("framework:CoreFoundation");
      write(metadata, capabilities.dump());
      const auto systemUsage = vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, target);
      require(systemUsage && systemUsage->components.at("Standard").systemRequirements.size() == systems.size(),
          "SDK provider rejected native system requirements or changed their ordered spelling: " + issue);
      for (const auto requirement : {"unknown_system_library", "ws2_32", "crypt32"})
      {
        if (std::string_view{test.platform} == "Windows" && std::string_view{requirement} != "unknown_system_library") continue;
        auto unqualified = document;
        unqualified["components"]["Standard"]["system"] = Json::array({requirement});
        write(metadata, unqualified.dump());
        require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, target) &&
            issue.find("system requirement") != issue.npos, "unqualified legacy system requirement reached native planning");
      }
      systems.push_back(std::string_view{test.platform} == "Windows" ? "dynamic-loader" : "user32");
      write(metadata, capabilities.dump());
      require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, target) &&
          issue.find("system requirement") != issue.npos, "incompatible SDK system requirement reached native planning");
      systems = Json::array({"framework:-Wl,injected"}); write(metadata, capabilities.dump());
      require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, target) &&
          issue.find("system requirement") != issue.npos, "command-like SDK capability was accepted");
      auto wrong = target; wrong.architecture = target.architecture == n::NativeArchitecture::x86_64 ? n::NativeArchitecture::aarch64 : n::NativeArchitecture::x86_64;
      write(metadata, document.dump());
      require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, wrong) && issue.find("architecture") != issue.npos,
          "wrong SDK architecture was admitted");
      auto invalid = document; invalid["binary_abi"] = "unsupported"; write(metadata, invalid.dump());
      require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, target) && issue.find("binary ABI") != issue.npos,
          "invalid SDK binary ABI failed for an unrelated cause");
      invalid = document; invalid["format"] = 4; write(metadata, invalid.dump());
      require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, target) && issue.find("format") != issue.npos,
          "unknown SDK metadata format was silently accepted");
    }
    const auto nativeDocument = hostDocument;
#if defined(__linux__)
    {
      fs::create_directory(prefix / "lib");
      const auto source = prefix / "value.cpp", image = prefix / "lib/provider.so";
      write(source, "extern \"C\" int sdk_value(){return 41;}\n");
      const auto text = [](const fs::path &file) { const auto bytes = file.u8string(); return std::string{bytes.begin(), bytes.end()}; };
      vix::engine::process::Command command;
      command.argv = {VIX_CLI_TEST_COMPILER, "-shared", "-fPIC", "-Wl,-soname,libfixture.so", text(source), "-o", text(image)};
      command.workingDirectory = prefix;
      vix::engine::process::ObservationOptions options; options.timeout = std::chrono::seconds{15}; options.retainedBytes = 1024 * 1024;
      options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
      const auto compiled = vix::engine::process::observe(command, options);
      require(compiled.started && compiled.exitCode == 0 && compiled.captureComplete && !compiled.timedOut,
          "cannot produce real SDK provider image: " + compiled.stderrEvidence);
      const auto digest = vix::engine::sha256_file(image); require(digest.has_value(), "cannot fingerprint real SDK image");
      const auto host = n::native_host_source_platform();
      hostDocument["architecture"] = n::to_string(*host.architecture); hostDocument["compiler_target"] = "";
      auto &component = hostDocument["components"]["Standard"];
      component["kind"] = "shared"; component["library"] = "lib/provider.so"; component["library_sha256"] = *digest;
      write(metadata, hostDocument.dump());
      std::string issue;
      const auto usage = vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false,
          host);
      require(usage && issue.empty() && usage->components.at("Standard").runtime &&
          usage->components.at("Standard").runtime->name == "libfixture.so" && usage->components.at("Standard").runtime->sha256 == *digest,
          "SDK shared component lost its actual image identity: " + issue);
      component["runtime"] = "lib/provider.so"; component["runtime_identity"] = "incorrect.so";
      write(metadata, hostDocument.dump());
      require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false,
          host) && issue.find("loader identity") != issue.npos,
          "contradictory SDK runtime identity reached the native planner");
    }
#endif
    native_project_metadata(prefix, nativeDocument);
    write(metadata, std::string(2 * 1024 * 1024 + 1, ' '));
    std::string issue;
    require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue) && issue.find("bounded") != issue.npos,
        "oversized SDK metadata reached unbounded parsing");
    fs::remove(metadata);
    require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue) && issue.find("SDK file cannot be read") != issue.npos,
        "missing metadata at a Unicode SDK prefix lost its useful admission diagnostic");
    std::cout << checks << " SDK metadata target checks passed; declarations are not platform qualification\n";
    return 0;
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
