#include <vix/cli/distribution/DevelopmentReadiness.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include "DistributionTestDirectory.hpp"
#include <atomic>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace d = vix::cli::distribution;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
}

int main()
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
