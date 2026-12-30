#include <vix/cli/project/native/SdkUsage.hpp>
#include <vix/engine/NativeToolchain.hpp>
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
  void require(bool value, const char *message) { ++checks; if (!value) throw std::runtime_error(message); }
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
      write(metadata, document.dump());
      const auto target = n::native_source_platform_from_compiler_target(test.triple);
      std::string issue{"stale caller issue"};
      const auto usage = vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, target);
      require(usage && issue.empty() && usage->targetPlatform.operatingSystem == target.operatingSystem &&
          usage->targetPlatform.architecture == target.architecture && usage->compilerTarget == test.triple,
          "SDK provider lost explicit target facts or retained a stale error");
      n::NativeToolchainIdentity tool; tool.compilerTarget = test.triple; tool.cxxStandardLibrary = std::string_view{test.library} == "msvc" ? "msvc-stl" : test.library;
      require(n::native_sdk_target_issue(*usage, target, &tool).empty(), "SDK provider and Engine disagree on the shared target contract");
      auto wrong = target; wrong.architecture = target.architecture == n::NativeArchitecture::x86_64 ? n::NativeArchitecture::aarch64 : n::NativeArchitecture::x86_64;
      require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, wrong) && issue.find("architecture") != issue.npos,
          "wrong SDK architecture was admitted");
      auto invalid = document; invalid["binary_abi"] = "unsupported"; write(metadata, invalid.dump());
      require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, target) && issue.find("binary ABI") != issue.npos,
          "invalid SDK binary ABI failed for an unrelated cause");
      invalid = document; invalid["format"] = 3; write(metadata, invalid.dump());
      require(!vix::cli::project::native::load_native_sdk_usage(prefix, {"Standard"}, issue, false, target) && issue.find("format") != issue.npos,
          "unknown SDK metadata format was silently accepted");
    }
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
