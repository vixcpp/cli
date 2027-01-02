#include "SdkPreparation.hpp"
#include <vix/cli/distribution/NativeSdkAssembly.hpp>
#include <vix/cli/project/native/SdkComponentContract.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/detail/tomlplusplus/toml.hpp>

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace
{
  namespace fs = std::filesystem;
  namespace n = vix::engine::native;
  namespace p = vix::cli::project::native;
  namespace u = vix::cli::util;

  [[noreturn]] void reject(const std::string &message)
  { throw std::runtime_error(message); }

  std::string text(const toml::table &table, std::string_view name, bool required = true)
  {
    const auto node = table[name];
    if (!node && !required) return {};
    const auto value = node.value_exact<std::string>();
    if (!value || value->empty() || value->size() > 4096 ||
        std::any_of(value->begin(), value->end(), [](unsigned char byte) { return byte < 32 || byte == 127; }))
      reject(std::string{name} + " must be a nonempty bounded string without control characters");
    return *value;
  }

  toml::table read_spec(const fs::path &path)
  {
    std::ifstream input(path, std::ios::binary);
    if (!input) reject("cannot read SDK preparation specification");
    std::array<char, 8192> buffer{};
    std::string bytes;
    while (input.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || input.gcount())
    {
      const auto count = static_cast<std::size_t>(input.gcount());
      if (count > 1024u * 1024u - bytes.size()) reject("SDK preparation specification exceeds 1 MiB");
      bytes.append(buffer.data(), count);
    }
    if (!input.eof() || input.bad()) reject("SDK preparation specification could not be read completely");
    return toml::parse(bytes, u::native_path_text(path));
  }
}

int prepare_sdk_from_spec(const std::filesystem::path &path)
try
{
  const auto absolute = fs::absolute(path).lexically_normal();
  const auto table = read_spec(absolute);
  constexpr std::string_view allowed[]{"format", "project-root", "state-directory", "output-prefix", "target",
      "profile", "version", "revision", "compiler", "c-compiler", "sysroot", "target-triple", "jobs", "components", "compatibility-targets"};
  for (const auto &[key, value] : table)
  {
    (void)value;
    if (std::find(std::begin(allowed), std::end(allowed), key.str()) == std::end(allowed))
      reject("unknown SDK preparation field: " + std::string{key.str()});
  }
  const auto format = table["format"].value_exact<std::int64_t>();
  if (!format || *format != 1) reject("SDK preparation format must be 1");
  const auto jobs = table["jobs"].value_exact<std::int64_t>();
  if (table["jobs"] && (!jobs || *jobs < 1 || *jobs > 256)) reject("jobs must be an integer from 1 through 256");
  const auto versionText = text(table, "version");
  const auto version = p::parse_version_requirement_constraint("exact=" + versionText, u::native_path_text(absolute));
  if (!version.valid()) reject("version must be an exact native semantic version");
  const auto revision = text(table, "revision");
  if (revision.size() != 40 || !std::all_of(revision.begin(), revision.end(), [](char byte) {
        return (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f'); }))
    reject("revision must be an exact lowercase 40-digit source revision");
  const auto resolve = [&](std::string_view name, bool required = true) {
    const auto value = text(table, name, required);
    return value.empty() ? fs::path{} : (absolute.parent_path() / u::native_path_from_text(value)).lexically_normal();
  };
  const auto *declaredComponents = table["components"].as_table();
  if (!declaredComponents || declaredComponents->empty() || declaredComponents->size() > p::sdkComponentContracts.size())
    reject("components must name a nonempty subset of the official SDK catalog");
  std::map<std::string, std::string> components;
  for (const auto &[key, value] : *declaredComponents)
  {
    (void)value;
    if (!p::find_sdk_component(key.str())) reject("unknown official SDK component: " + std::string{key.str()});
    components.emplace(key.str(), text(*declaredComponents, key.str()));
  }
  std::map<std::string, std::string> compatibilityTargets;
  if (table["compatibility-targets"])
  {
    const auto *declared = table["compatibility-targets"].as_table();
    if (!declared || declared->size() > 128) reject("compatibility-targets must be a bounded target binding table");
    for (const auto &[key, value] : *declared)
    {
      (void)value;
      compatibilityTargets.emplace(key.str(), text(*declared, key.str()));
    }
  }
  vix::engine::NativeBuildRequest request;
  request.projectRoot = resolve("project-root");
  request.stateDirectory = resolve("state-directory");
  const auto prefix = resolve("output-prefix");
  request.target = text(table, "target");
  request.profile = text(table, "profile");
  if (request.profile != "debug" && request.profile != "release") reject("profile must be debug or release");
  request.compiler = text(table, "compiler", false);
  request.cCompiler = text(table, "c-compiler", false);
  // Compiler locators follow Engine's ordinary tool resolution. Explicit
  // relative locators are anchored here, while bare names retain PATH lookup.
  for (auto *compiler : {&request.compiler, &request.cCompiler})
    if (compiler->find_first_of("/\\") != std::string::npos)
      *compiler = u::native_path_text((absolute.parent_path() / u::native_path_from_text(*compiler)).lexically_normal());
  request.sysroot = resolve("sysroot", false);
  if (table["target-triple"]) request.targetTriple = text(table, "target-triple");
  request.jobs = jobs ? static_cast<int>(*jobs) : 2;
  request.forwardInterrupts = true;
  request.controls.retainInputSnapshots = true;
  request.requireStandardLibraryObservation = true;
  const auto workspace = n::load_native_workspace(request.projectRoot, nullptr, nullptr,
      n::ConditionalInputAvailability::deferred_to_native_plan);
  if (!workspace.valid())
    reject(workspace.issues.empty() ? "native workspace could not be loaded" :
        workspace.issues.front().fieldPath + ": " + workspace.issues.front().message);
  if (!workspace.value->targetIdentities.contains(*request.target)) reject("target does not identify a native workspace target");
  for (const auto &[component, target] : components)
    if (!workspace.value->targetIdentities.contains(target)) reject("components." + component + " names an unknown workspace target");
  const auto built = vix::engine::Engine{}.build(request);
  if (!built.success())
  {
    std::cerr << "vix-release-tool: native SDK build failed: " << built.diagnostic << '\n';
    for (const auto &task : built.execution.taskResults)
      if (!task.errorMessage.empty() || !task.stdoutEvidence.empty() || !task.stderrEvidence.empty())
        std::cerr << task.errorMessage << '\n' << task.stdoutEvidence << task.stderrEvidence;
    return 1;
  }
  const auto assembled = vix::cli::distribution::assemble_native_sdk(*workspace.value, built, components,
      prefix, revision, nullptr, std::get<n::ExactVersion>(*version.value).version, compatibilityTargets);
  if (!assembled.valid()) reject(assembled.error ? assembled.error->message : "native SDK candidate could not be assembled");
  std::cout << "Native SDK candidate: " << u::native_path_text(assembled.value->prefix) << '\n'
            << "Explicit files: " << assembled.value->files.size() << '\n'
            << "Build tasks: " << built.plan.tasks.size() << '\n'
            << "Candidate unchanged: " << (assembled.value->unchanged ? "yes" : "no") << '\n';
  return 0;
}
catch (const toml::parse_error &error)
{
  std::cerr << "vix-release-tool: invalid SDK preparation TOML: " << error.description() << '\n';
  return 1;
}
catch (const std::exception &error)
{
  std::cerr << "vix-release-tool: SDK preparation failed: " << error.what() << '\n';
  return 1;
}
