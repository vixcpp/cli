#include <vix/cli/project/cmake/CMakeFileApi.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <nlohmann/json.hpp>
namespace fs = std::filesystem;
namespace cm = vix::cli::project::cmake;
namespace
{
  void require(bool value, const char *message) { if (!value) throw std::runtime_error(message); }
  struct Root
  {
    fs::path path;
    Root()
    {
      for (unsigned attempt = 0; attempt < 100; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix configured toolchain " +
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { path = fs::canonical(candidate); return; }
      }
      throw std::runtime_error("cannot claim configured toolchain fixture");
    }
    ~Root() { std::error_code ignored; fs::remove_all(path, ignored); }
  };
  void write(const fs::path &path, std::string_view text)
  { std::ofstream output(path, std::ios::binary); output << text; require(output.good(), "cannot write toolchain fixture"); }
}
int main()
{
  try
  {
    Root root;
    require(cm::prepare_cmake_file_api_query(root.path).success(), "cannot prepare File API queries");
    require(fs::is_regular_file(root.path / ".cmake/api/v1/query/client-vix/toolchains-v1"), "configured toolchain query missing");
    require(!cm::load_cmake_file_api_toolchains(root.path).success(), "missing metadata invented a host toolchain");
    const auto reply = root.path / ".cmake/api/v1/reply"; fs::create_directory(reply);
    const auto index = reply / "index-test.json", document = reply / "toolchains.json";
    const std::string validIndex = R"({"reply":{"client-vix":{"toolchains-v1":{"version":{"major":1,"minor":0},"jsonFile":"toolchains.json"}}}})";
    write(index, validIndex);
    const auto compilerPath = root.path / "configured tools/clang++";
    const auto compilerJson = nlohmann::json{{"language", "CXX"}, {"compiler", {{"path", compilerPath.generic_string()},
        {"id", "Clang"}, {"version", "18.0.3"}, {"target", "aarch64-none-linux-android21"}}}};
    const std::string compiler = compilerJson.dump();
    const auto wrap = [](const std::string &entries) { return "{\"kind\":\"toolchains\",\"version\":{\"major\":1,\"minor\":0},\"toolchains\":[" + entries + "]}"; };
    write(document, wrap(compiler));
    const auto observed = cm::load_cmake_file_api_toolchains(root.path);
    require(observed.success() && observed.toolchains.size() == 1 && observed.toolchains[0].target == "aarch64-none-linux-android21" &&
        observed.toolchains[0].compiler == compilerPath, "configured compiler facts were replaced by host guesses");
    auto noTarget = compilerJson; noTarget["compiler"].erase("target");
    write(document, wrap(noTarget.dump()));
    const auto unknown = cm::load_cmake_file_api_toolchains(root.path);
    require(unknown.success() && !unknown.toolchains[0].target, "an absent compiler target was invented");
    auto wrongPath = compilerJson; wrongPath["compiler"]["path"] = "relative";
    auto wrongType = compilerJson; wrongType["compiler"]["target"] = 42;
    for (const auto &invalid : std::vector<std::string>{"", "{", wrap(compiler + "," + compiler), wrap(wrongPath.dump()), wrap(wrongType.dump())})
    {
      write(document, invalid); require(!cm::load_cmake_file_api_toolchains(root.path).success(), "invalid configured compiler metadata was accepted");
    }
    write(document, wrap(compiler));
    write(index, R"({"reply":{"client-vix":{"toolchains-v1":{"version":{"major":1,"minor":0},"jsonFile":"../toolchains.json"}}}})");
    require(!cm::load_cmake_file_api_toolchains(root.path).success(), "File API reference escaped its reply directory");
    write(index, validIndex); write(document, std::string(16 * 1024 * 1024 + 1, ' '));
    require(!cm::load_cmake_file_api_toolchains(root.path).success(), "configured toolchain size limit was ignored");
    write(document, wrap(compiler));
    write(index, R"({"reply":{"client-vix":{"toolchains-v1":{"version":{"major":4294967297,"minor":0},"jsonFile":"toolchains.json"}}}})");
    require(!cm::load_cmake_file_api_toolchains(root.path).success(), "overflowing File API version wrapped into a supported version");
    write(index, validIndex);
    std::string repeated;
    for (unsigned indexValue = 0; indexValue < 65; ++indexValue)
      repeated += (indexValue ? "," : "") + std::string{"{\"language\":\"CUSTOM"} + std::to_string(indexValue) + "\"}";
    write(document, wrap(repeated));
    require(!cm::load_cmake_file_api_toolchains(root.path).success(), "configured language count exceeded its bound");
    std::cout << "configured CMake toolchains: provenance, unavailable facts, bounded malformed inputs and reference containment passed\n";
  }
  catch (const std::exception &error) { std::cerr << error.what() << '\n'; return 1; }
}
