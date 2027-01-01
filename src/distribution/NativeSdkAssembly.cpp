#include <vix/cli/distribution/NativeSdkAssembly.hpp>
#include <vix/cli/distribution/NativeSdkCmake.hpp>
#include <vix/cli/project/native/Validation.hpp>
#include <vix/cli/project/native/SdkComponentContract.hpp>
#include <vix/cli/project/native/SdkUsage.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/engine/NativeBuild.hpp>
#include <vix/engine/NativeBuildLock.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeWorkspace.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/engine/detail/PortableOutputPath.hpp>
#include "DistributionTreePublication.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <stdexcept>

namespace vix::cli::distribution
{
  namespace fs = std::filesystem;
  namespace n = vix::engine::native;
  namespace p = vix::cli::project::native;
  Result<std::string> project_native_target_sdk_identity(const n::NativeToolchainIdentity &toolchain,
      const n::Version &version)
  {
    const auto platform = n::native_source_platform_from_compiler_target(toolchain.compilerTarget);
    const auto error = [](std::string message) -> Result<std::string> {
      return {{}, Error{ErrorCode::invalid_distribution, "native target SDK identity: " + std::move(message)}};
    };
    if (!p::valid_semver(version) || !platform.operatingSystem || !platform.architecture ||
        toolchain.compilerVersion.size() > 8192 || toolchain.compilerTarget.size() > 4096)
      return error("version or observed target facts are invalid");
    std::string target;
    if (*platform.operatingSystem == n::NativeOperatingSystem::android)
    {
      if (!platform.androidApi || *platform.androidApi < 1) return error("observed Android API is missing");
      const auto architecture = *platform.architecture;
      const auto abi = architecture == n::NativeArchitecture::aarch64 ? "arm64-v8a" :
          architecture == n::NativeArchitecture::x86_64 ? "x86_64" :
          architecture == n::NativeArchitecture::arm32 ? "armeabi-v7a" :
          architecture == n::NativeArchitecture::x86_32 ? "x86" : "";
      if (std::string_view{abi}.empty()) return error("Android architecture has no supported ABI identity");
      target = "android-" + std::string{abi} + "-api" + std::to_string(*platform.androidApi);
    }
    else if (*platform.operatingSystem == n::NativeOperatingSystem::wasi)
    {
      if (!n::native_compiler_targets_equivalent("wasm32-wasip2", toolchain.compilerTarget))
        return error("target distribution requires the supported wasm32-wasip2 environment");
      target = "wasm32-wasip2";
    }
    else return {std::string{}, {}};
    const auto versionText = std::to_string(version.major) + '.' + std::to_string(version.minor) + '.' +
        std::to_string(version.patch) + (version.prerelease ? '-' + *version.prerelease : "");
    using Json = nlohmann::json;
    return {"format = 1\nversion = " + Json(versionText).dump() + "\ntarget = " + Json(target).dump() +
        "\ntoolchain = " + Json(toolchain.compilerFamily + " " + toolchain.compilerVersion + " " +
            toolchain.compilerTarget).dump() + "\n", {}};
  }
  namespace
  {
    struct Cancelled {};
    void stop(const std::atomic<bool> *requested)
    { if (requested && requested->load()) throw Cancelled{}; }
    [[noreturn]] void reject(std::string message)
    { throw std::runtime_error("native SDK assembly: " + std::move(message)); }
  }

  static Result<NativeSdkAssembly> assemble_native_sdk_impl(const n::NativeWorkspace &workspace,
      const vix::engine::NativeBuildResult &built, const std::map<std::string, std::string> &components,
      const fs::path &requestedPrefix, std::string_view revision, const std::atomic<bool> *stopRequested,
      const n::Version *version, const std::map<std::string, std::string> &compatibilityTargets = {})
  try
  {
    stop(stopRequested);
    if (version && !p::valid_semver(*version)) reject("distribution version is invalid");
    if (revision.size() != 40 || !std::all_of(revision.begin(), revision.end(), [](char c) {
          return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
      reject("an exact distribution revision is required");
    std::error_code error;
    const auto requested = fs::absolute(requestedPrefix, error).lexically_normal();
    if (error || n::detail::portable_output_component_issue(util::native_path_text(requested.filename())))
      reject("output prefix needs a portable final directory name");
    const auto parent = fs::canonical(requested.parent_path(), error);
    if (error || !detail::ordinary_directory(parent)) reject("output parent must be an existing ordinary owned directory");
    for (auto ancestor = parent; !ancestor.empty(); ancestor = ancestor.parent_path())
    {
      for (const auto &project : workspace.projects)
        if (fs::equivalent(ancestor, project.root, error) && !error)
          reject("output parent must be outside every workspace source root");
      if (ancestor == ancestor.parent_path()) break;
    }
    n::NativeBuildLock lock{parent, stopRequested};
    if (!lock.valid())
    {
      if (lock.cancelled()) throw Cancelled{};
      reject("output transaction lock could not be acquired");
    }
    stop(stopRequested);
    const auto exported = project_native_sdk_export(workspace, built, components, compatibilityTargets);
    if (!exported.valid()) return {{}, exported.error};
    std::map<std::string, std::string> compatibility;
    if (version)
    {
      auto projected = project_native_sdk_cmake(*exported.value, *version);
      if (!projected.valid()) return {{}, projected.error};
      compatibility = std::move(*projected.value);
    }
    stop(stopRequested);
    const auto manifest = p::serialize_native_manifest(p::NativeProject{exported.value->project});
    if (!manifest.valid()) reject("SDK native project could not be serialized");
    NativeSdkAssembly result; result.prefix = parent / requested.filename();
    result.files = exported.value->files;
    fs::path staging;
    static std::atomic<unsigned long long> sequence{0};
    for (unsigned attempt = 0; attempt < 128; ++attempt)
    {
      stop(stopRequested);
      const auto name = ".vix-sdk-stage-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
          '-' + std::to_string(sequence.fetch_add(1));
      const auto candidate = parent / name;
      if (fs::create_directory(candidate)) { staging = candidate; break; }
    }
    if (staging.empty()) reject("cannot claim isolated output staging");
    detail::OwnedDistributionStage cleanup{staging};
    std::uintmax_t candidateBytes = 0;
    for (const auto &file : exported.value->files)
    {
      stop(stopRequested);
      const auto destination = staging / util::native_path_from_text(file.destination);
      fs::create_directories(destination.parent_path());
      std::ifstream input(file.source, std::ios::binary);
      std::ofstream output(destination, std::ios::binary);
      std::array<char, 65536> buffer{};
      std::uintmax_t bytes = 0;
      while (input.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || input.gcount())
      {
        stop(stopRequested);
        const auto count = static_cast<std::uintmax_t>(input.gcount());
        if (count > 256u * 1024u * 1024u - bytes) reject("source file grew beyond its admitted byte limit");
        if (count > 512u * 1024u * 1024u - candidateBytes) reject("complete SDK candidate exceeds its 512 MiB budget");
        bytes += count;
        candidateBytes += count;
        output.write(buffer.data(), input.gcount());
        if (!output) reject("explicit output file could not be copied");
      }
      output.close();
      if (!input.eof() || input.bad() || !output || vix::engine::sha256_file_bounded(destination, bytes) != file.sha256)
        reject("copied file differs from its verified native inventory");
    }
    const auto write = [&](std::string destination, const std::string &bytes) {
      stop(stopRequested);
      if (bytes.size() > 512u * 1024u * 1024u - candidateBytes) reject("complete SDK candidate exceeds its 512 MiB budget");
      candidateBytes += bytes.size();
      const auto path = staging / util::native_path_from_text(destination);
      fs::create_directories(path.parent_path());
      std::ofstream output(path, std::ios::binary); output << bytes; output.close();
      if (!output) reject("candidate metadata could not be written");
      result.files.push_back({{}, std::move(destination), vix::engine::sha256_hex(bytes)});
    };
    write("vix.toml", *manifest.text);
    for (const auto &[path, bytes] : compatibility) write(path, bytes);
    if (version)
    {
      const auto identity = project_native_target_sdk_identity(exported.value->toolchain, *version);
      if (!identity.valid()) return {{}, identity.error};
      if (!identity.value->empty()) write("share/vix/target-sdk.toml", *identity.value);
    }
    using Json = nlohmann::json;
    const auto &toolchain = exported.value->toolchain;
    const auto platform = n::native_source_platform_from_compiler_target(toolchain.compilerTarget);
    const auto system = platform.operatingSystem;
    if (!system || !platform.architecture) reject("observed target facts are incomplete");
    const auto os = *system == n::NativeOperatingSystem::windows ? "Windows" :
        *system == n::NativeOperatingSystem::macos ? "Darwin" :
        *system == n::NativeOperatingSystem::linux_ ? "Linux" :
        *system == n::NativeOperatingSystem::android ? "Android" : "WASI";
    const auto abi = *system == n::NativeOperatingSystem::windows ? "MSVC" :
        *system == n::NativeOperatingSystem::macos ? "Mach-O" : *system == n::NativeOperatingSystem::wasi ? "WASM" : "ELF";
    const auto compiler = toolchain.compilerFamily == "gcc" ? "GNU" :
        toolchain.compilerFamily == "clang" ? "Clang" : toolchain.compilerFamily == "apple-clang" ? "AppleClang" :
        toolchain.compilerFamily == "msvc" ? "MSVC" : "unknown";
    Json metadata{{"format", 3}, {"distribution", revision}, {"platform", os},
        {"architecture", n::to_string(*platform.architecture)}, {"binary_abi", abi},
        {"compiler_id", compiler}, {"compiler_version", toolchain.compilerVersion},
        {"compiler_target", toolchain.compilerTarget}, {"library_architecture", ""},
        {"cxx_standard_library", toolchain.cxxStandardLibrary},
        {"libstdcxx_abi", toolchain.cxxStandardLibrary == "libstdc++" ?
            exported.value->effectiveLibstdcxxAbi.value_or(toolchain.libstdcxxAbi) : "not-applicable"},
        {"native_project_sha256", vix::engine::sha256_hex(*manifest.text)},
        {"artifact_sha256", exported.value->artifactDigests}, {"components", Json::object()}};
    for (const auto &[component, target] : exported.value->components)
    {
      const auto *contract = p::find_sdk_component(component);
      if (!contract) reject("component is outside the official SDK contract");
      metadata["components"][component] = {{"target", target}, {"status", "integrated"},
          {"cmake_target", contract->cmakeTarget}, {"cmake_component", contract->cmakeComponent}};
    }
    Json provenance{{"format", 1}, {"distribution", revision}, {"configuration", exported.value->buildConfiguration},
        {"toolchain_identity_sha256", vix::engine::sha256_hex(n::native_toolchain_identity_material(toolchain))},
        {"manifests", Json::object()}};
    if (version) provenance["version"] = std::to_string(version->major) + '.' + std::to_string(version->minor) + '.' +
        std::to_string(version->patch) + (version->prerelease ? '-' + *version->prerelease : "");
    for (const auto &project : workspace.projects) provenance["manifests"][project.member] = project.manifestIdentity;
    write("share/vix/native-sdk-usage.json", metadata.dump(2) + '\n');
    // Release assembly consumes this finite native publication inventory,
    // never a source/include scan or a parse of generated CMake exports. The
    // provenance file excludes itself; the outer release inventory/signature
    // authenticates that file together with the complete SDK payload.
    provenance["files"] = Json::object();
    for (const auto &file : result.files)
      provenance["files"][file.destination] = {{"sha256", file.sha256},
          {"bytes", fs::file_size(staging / util::native_path_from_text(file.destination))}};
    write("share/vix/native-sdk-build.json", provenance.dump(2) + '\n');
    std::string issue;
    const auto validated = p::load_native_sdk_usage(staging, {}, issue, true, platform);
    if (!validated) reject("candidate metadata does not satisfy the native provider contract: " + issue);
    vix::engine::process::ObservationOptions observation; observation.stopRequested = stopRequested;
    for (const auto &snapshot : built.verifiedInputSnapshots)
    {
      stop(stopRequested);
      if (!n::native_input_snapshot_matches(snapshot, issue, &observation))
      { stop(stopRequested); reject("successful build inputs changed before candidate publication: " + issue); }
    }
    for (auto &file : result.files)
    {
      stop(stopRequested);
      if (vix::engine::sha256_file_bounded(staging / util::native_path_from_text(file.destination),
          256u * 1024u * 1024u) != file.sha256) reject("candidate output changed before publication");
      file.source = result.prefix / util::native_path_from_text(file.destination);
    }
    stop(stopRequested);
    if (fs::canonical(requested.parent_path(), error) != parent || error)
      reject("output parent locator changed before publication");
    const auto promoted = detail::promote_release_tree(staging, result.prefix, "verified native SDK candidate");
    if (!promoted.valid()) return {{}, promoted.error};
    if (*promoted.value) cleanup.release(); // The old staging locator grants no deletion ownership after rename.
    result.unchanged = !*promoted.value;
    return {std::move(result), {}};
  }
  catch (const Cancelled &)
  { return {{}, Error{ErrorCode::staging_failed, "native SDK assembly cancelled before publication"}}; }
  catch (const fs::filesystem_error &)
  { return {{}, Error{ErrorCode::staging_failed, "native SDK assembly contains an unavailable or conflicting filesystem path"}}; }
  catch (const std::exception &error)
  { return {{}, Error{ErrorCode::staging_failed, error.what()}}; }

  Result<NativeSdkAssembly> assemble_native_sdk(const n::NativeWorkspace &workspace,
      const vix::engine::NativeBuildResult &built, const std::map<std::string, std::string> &components,
      const fs::path &prefix, std::string_view revision, const std::atomic<bool> *stopRequested)
  { return assemble_native_sdk_impl(workspace, built, components, prefix, revision, stopRequested, nullptr); }

  Result<NativeSdkAssembly> assemble_native_sdk(const n::NativeWorkspace &workspace,
      const vix::engine::NativeBuildResult &built, const std::map<std::string, std::string> &components,
      const fs::path &prefix, std::string_view revision, const std::atomic<bool> *stopRequested, const n::Version &version,
      const std::map<std::string, std::string> &compatibilityTargets)
  { return assemble_native_sdk_impl(workspace, built, components, prefix, revision, stopRequested, &version, compatibilityTargets); }
}
