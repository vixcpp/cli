#include <vix/cli/distribution/DevelopmentReadiness.hpp>
#include <vix/cli/distribution/ToolchainProvider.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include "DistributionTestDirectory.hpp"
#include <atomic>
#include <fstream>
#include <future>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace fs = std::filesystem;
namespace d = vix::cli::distribution;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
}

int main(int argc, char **argv)
try
{
  vix::cli::tests::DistributionTestDirectory fixture{"development-readiness"};
  std::ofstream(fixture.root / "maintainer-data") << "preserve";
  const auto intact = [&] {
    require(fs::is_regular_file(fixture.root / "maintainer-data"), "readiness retired caller content");
    for (const auto &entry : fs::directory_iterator(fixture.root))
      require(entry.path().filename() == "maintainer-data", "readiness left an owned stage behind");
  };
  d::DevelopmentReadinessRequest request;
  request.scratchParent = fixture.root;
  request.compiler = VIX_CLI_TEST_COMPILER;
  request.cCompiler = VIX_CLI_TEST_C_COMPILER;
  if (argc == 2 && std::string_view{argv[1]} == "--concurrent")
  {
    auto first = std::async(std::launch::async, [&] { return d::inspect_development_readiness(request); });
    auto second = std::async(std::launch::async, [&] { return d::inspect_development_readiness(request); });
    const auto a = first.get(), b = second.get();
    if (!a.executed || !b.executed) std::cerr << a.issue << '\n' << b.issue << '\n';
    require(a.executed && b.executed && !a.sdkVerified && !b.sdkVerified,
        "independent concurrent readiness operations failed or invented SDK readiness");
    intact();
    std::cout << "Concurrent Engine readiness probes preserve independent ownership: PASS\n";
    return 0;
  }
  require(argc == 1, "invalid development readiness test arguments");
  auto result = d::inspect_development_readiness(request);
  if (!result.executed) std::cerr << result.issue << '\n';
  require(result.compiledCAndCxx && result.archived && result.linked && result.executed,
      "real C/C++ compilation, archiving, linkage and native execution failed");
  require(!result.ready() && !result.sdkVerified && result.issue.find("SDK") != std::string::npos,
      "compiler presence was incorrectly certified as SDK readiness");
  require(result.build.tasksRun >= 6, "readiness did not exercise the expected native build stages");
  intact();
  request.compiler = vix::cli::util::native_path_text(fixture.root / "missing-compiler");
  result = d::inspect_development_readiness(request);
  require(!result.ready() && !result.executed && !result.issue.empty(), "missing compiler was admitted");
  require(result.unavailableTools == std::vector{d::DevelopmentComponent::cxx_compiler} && result.explicitSelectionUnavailable,
      "unavailable explicit C++ compiler was substituted or confused with another component");
  intact();
  request.compiler.clear(); request.cCompiler.clear();
  const auto emptyTools = fixture.root / "empty-tools"; fs::create_directory(emptyTools);
  request.environment = vix::engine::native::NativeToolchainEnvironment{{
      {"PATH", vix::cli::util::native_path_text(emptyTools)}, {"PATHEXT", ".EXE"}}};
  result = d::inspect_development_readiness(request);
  require(!result.ready() && !result.explicitSelectionUnavailable && result.unavailableTools ==
      std::vector{d::DevelopmentComponent::c_compiler, d::DevelopmentComponent::cxx_compiler},
      "missing default C/C++ tools were not observed independently");
  fs::remove(emptyTools); request.environment.reset();
  intact();
  std::atomic<bool> stop{true}; request.stopRequested = &stop;
  result = d::inspect_development_readiness(request);
  require(result.cancelled && !result.ready() && result.build.tasksRun == 0, "pre-cancelled readiness performed work");
  intact();
  request.stopRequested = nullptr; request.scratchParent = fixture.root / "maintainer-data";
  result = d::inspect_development_readiness(request);
  require(!result.ready() && result.issue.find("scratch") != std::string::npos, "invalid scratch parent was admitted");
  intact();
  std::cout << "Development readiness: real native C/C++ stages, incomplete SDK status, failure, cancellation and ownership PASS\n";
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
