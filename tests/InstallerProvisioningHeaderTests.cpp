#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeManifest.hpp>
#include <vix/engine/Process.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include "DistributionTestDirectory.hpp"
#include <algorithm>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace n = vix::engine::native;
namespace
{
  void require(bool condition, const char *message)
  { if (!condition) throw std::runtime_error(message); }
}

int main()
try
{
  vix::cli::tests::DistributionTestDirectory fixture{"installer-public-inputs"};
  const auto root = fixture.root / "source";
  fs::create_directories(root);
  fs::copy_file(vix::cli::util::native_path_from_text(VIX_CLI_TEST_SOURCE_DIR) / "tools/vix-installer/vix_installer_provisioned.hpp.in",
      root / "authority.hpp.in");
  std::ofstream source(root / "main.cpp");
  source << "#include <authority.hpp>\n#include <iostream>\nint main(){std::cout<<vix_installer::provisioned::release_trust_hex"
      "<<':'<<vix_installer::provisioned::distribution_source_hex;}\n";
  source.close(); require(source.good(), "cannot write installer authority fixture");
  auto parsed = n::parse_native_manifest_text(R"(format=2
[project]
name='installer-authority-fixture'
[[targets]]
name='probe'
kind='executable'
sources=['main.cpp']
[[targets.configured-headers]]
input='authority.hpp.in'
output='authority.hpp'
visibility='private'
values={VIX_INSTALLER_TRUST_HEX='',VIX_INSTALLER_SOURCE_HEX=''}
)");
  require(parsed.valid(), "installer authority fixture manifest is invalid");
  vix::engine::NativeBuildRequest request;
  request.projectRoot = root; request.sourceProject = *parsed.value;
  request.compiler = VIX_CLI_TEST_COMPILER;
  request.stateDirectory = fixture.root / "state";
  request.target = "probe"; request.profile = "release"; request.jobs = 1;
  const auto build = [&](std::string_view expected) {
    const auto result = vix::engine::Engine{}.build(request);
    if (!result.success())
    {
      std::cerr << result.diagnostic << '\n';
      for (const auto &task : result.execution.taskResults)
        std::cerr << task.errorMessage << task.stdoutEvidence << task.stderrEvidence;
    }
    require(result.success(), "installer authority compilation failed");
    const auto artifact = std::find_if(result.plan.artifacts.begin(), result.plan.artifacts.end(),
        [](const auto &item) { return item.target == "probe"; });
    require(artifact != result.plan.artifacts.end(), "installer authority executable was not published");
    vix::engine::process::Command command; command.argv = {vix::cli::util::native_path_text(artifact->path)};
    const auto ran = vix::engine::process::execute(command);
    require(ran.success() && ran.output == expected, "installer authority output differs from explicit inputs");
    return result;
  };
  (void)build(":");
  request.sourceProject->targets.front().configuredHeaders.front().values = {
      {"VIX_INSTALLER_TRUST_HEX", "cafe"}, {"VIX_INSTALLER_SOURCE_HEX", "babe"}};
  (void)build("cafe:babe");
  request.controls.compilerArguments = {"-DVIX_INSTALLER_TRUST_HEX=\"0123\"", "-DVIX_INSTALLER_SOURCE_HEX=\"4567\""};
  (void)build("0123:4567");
  const auto warm = build("0123:4567");
  require(warm.plan.tasks.empty(), "unchanged installer authority inputs repeated build work");
  request.controls.compilerArguments.clear();
  (void)build("cafe:babe");
  std::cout << "Configured/default and explicit native installer public inputs: PASS\n";
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
