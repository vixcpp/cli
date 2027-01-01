#include <vix/cli/distribution/DevelopmentReadiness.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeArtifactInfo.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include "DistributionTreePublication.hpp"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <stdexcept>

namespace vix::cli::distribution
{
  namespace fs = std::filesystem;
  namespace n = vix::engine::native;

  DevelopmentReadiness inspect_development_readiness(const DevelopmentReadinessRequest &request)
  {
    DevelopmentReadiness result;
    const auto stopped = [&] { return request.stopRequested && request.stopRequested->load(); };
    try
    {
      if (stopped()) { result.cancelled = true; result.issue = "development validation was cancelled"; return result; }
      const auto parent = fs::absolute(request.scratchParent).lexically_normal();
      if (request.scratchParent.empty() || !detail::ordinary_directory(parent))
        throw std::runtime_error("development validation requires an existing ordinary scratch directory");
      fs::path root;
      const auto token = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
      for (unsigned attempt = 0; attempt < 64; ++attempt)
      {
        const auto candidate = parent / (".vix-readiness-" + token + "-" + std::to_string(attempt));
        if (fs::create_directory(candidate)) { root = candidate; break; }
      }
      if (root.empty()) throw std::runtime_error("development validation could not claim an isolated directory");
      detail::OwnedDistributionStage stage{root};
      const auto write = [&](const char *name, const std::string &bytes) {
        std::ofstream stream{root / name, std::ios::binary};
        stream << bytes; stream.close();
        if (!stream) throw std::runtime_error("development validation could not write its probe source");
      };
      write("probe.c", "#include <stdio.h>\nint vix_readiness_c(void){return EOF < 0 ? 40 : 0;}\n");
      write("probe.cpp", "#include <string>\nstd::string vix_readiness_cxx(){return std::string(\"ready\");}\n");
      std::string main = "#include <iostream>\n#include <string>\n"
          "extern \"C\" int vix_readiness_c(void);\nstd::string vix_readiness_cxx();\n";
      if (request.sdk) main += "#include <vix/standard.hpp>\n#include <vix/files/Files.hpp>\n";
      main += "int main(){if(vix_readiness_c()!=40||vix_readiness_cxx()!=\"ready\")return 1;\n";
      if (request.sdk) main += "if(!vix::files::Path::from_utf8(\"readiness.txt\"))return 2;\n";
      main += "std::cout<<\"Vix development probe ready\\n\";}\n";
      write("main.cpp", main);
      n::NativeTarget c, cxx, app;
      c.name = "c-probe"; c.kind = n::TargetKind::static_library; c.sources = {"probe.c"};
      cxx.name = "cxx-probe"; cxx.kind = n::TargetKind::static_library; cxx.sources = {"probe.cpp"};
      app.name = "probe"; app.sources = {"main.cpp"};
      app.uses = {{n::UsageVisibility::private_, c.name}, {n::UsageVisibility::private_, cxx.name}};
      if (request.sdk) app.sdkRequirements = {{n::UsageVisibility::private_, "Standard"}, {n::UsageVisibility::private_, "Files"}};
      n::NativeProject project;
      project.format = 2; project.name = "vix-development-readiness";
      project.cStandard = n::CStandard::c11; project.cxxStandard = n::CxxStandard::cxx20;
      project.targets = {c, cxx, app};
      vix::engine::NativeBuildRequest build;
      build.projectRoot = root; build.sourceProject = std::move(project); build.target = app.name;
      build.profile = "release"; build.jobs = 1;
      build.compiler = request.compiler; build.cCompiler = request.cCompiler;
      build.environment = request.environment; build.usage = request.sdk;
      build.configurationInputs = request.configurationInputs; build.stopRequested = request.stopRequested;
      build.forwardInterrupts = request.forwardInterrupts;
      auto built = vix::engine::Engine{}.build(build);
      result.build = std::move(built.execution); result.toolchain = std::move(built.context.toolchain);
      if (!built.published || !result.build.success())
      {
        result.cancelled = stopped() || result.build.status == vix::engine::ExecutionStatus::Cancelled;
        result.issue = built.diagnostic.empty() ? "development probe compilation, archiving or linkage failed" : built.diagnostic;
        return result;
      }
      const auto host = n::native_host_source_platform();
      if (!n::native_host_toolchain_compatible(result.toolchain))
        throw std::runtime_error("development probe toolchain does not produce compatible native-host artifacts");
      fs::path executable;
      for (const auto &name : {c.name, cxx.name, app.name})
      {
        const auto artifact = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(),
            [&](const auto &item) { return item.target == name; });
        if (artifact == built.plan.artifacts.end()) throw std::runtime_error("development probe artifact was not published");
        const auto info = n::inspect_native_artifact(artifact->path);
        const auto issue = n::native_artifact_target_issue(info, host, name != app.name);
        if (!info.valid() || !issue.empty()) throw std::runtime_error("development probe artifact is incompatible: " +
            (info.valid() ? issue : info.issue));
        if (name == app.name) executable = artifact->path;
      }
      result.compiledCAndCxx = true; result.archived = true; result.linked = true;
      if (stopped()) { result.cancelled = true; result.issue = "development validation was cancelled"; return result; }
      vix::engine::process::Command command;
      command.argv = {util::native_path_text(executable)}; command.workingDirectory = root;
      command.mergeStdErr = false;
      if (request.environment) request.environment->apply(command);
      vix::engine::process::ObservationOptions options;
      options.retainedBytes = 64 * 1024; options.timeout = std::chrono::seconds{15};
      options.ownProcessGroup = true; options.retireDescendantsOnExit = true; options.stopRequested = request.stopRequested;
      options.forwardInterrupts = request.forwardInterrupts;
      result.run = vix::engine::process::observe(command, options);
      result.cancelled = stopped() || result.run.interrupted;
      result.executed = result.run.started && result.run.exitCode == 0 && result.run.terminatingSignal == 0 &&
          !result.run.timedOut && !result.cancelled && result.run.captureComplete && result.run.evidenceComplete &&
          result.run.stdoutEvidence == "Vix development probe ready\n";
      if (!result.executed) result.issue = "development probe did not execute successfully on the native host";
      else if (request.sdk) { result.sdkVerified = true; result.sdkComponents = {"Standard", "Files"}; }
      else result.issue = "native toolchain validated; Vix SDK compatibility has not been checked";
    }
    catch (const std::exception &error) { result.cancelled = stopped(); result.issue = error.what(); }
    return result;
  }
}
