#include <vix/cli/build/BuildStyle.hpp>
/**
 *
 *  @file DirectScriptRunner.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 *
 */
#include <vix/cli/ErrorHandler.hpp>
#include <vix/cli/Style.hpp>
#include <vix/cli/util/OperationProgress.hpp>
#include <vix/cli/commands/helpers/ProcessHelpers.hpp>
#include <vix/cli/commands/helpers/TextHelpers.hpp>
#include <vix/cli/commands/run/RunScriptHelpers.hpp>
#include <vix/cli/commands/run/detail/DirectScriptRunner.hpp>
#include <vix/cli/build/CompilationPolicy.hpp>
#include <vix/cli/build/ToolIdentity.hpp>
#include <vix/cli/util/Fs.hpp>
#include <vix/cli/errors/RawLogDetectors.hpp>
#include <vix/engine/DependencyFile.hpp>
#include <vix/engine/Engine.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/InterruptionScope.hpp>
#include <vix/engine/NativeToolchain.hpp>
#include <vix/engine/NativeSdkProject.hpp>
#include <vix/engine/NativeRuntime.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/engine/ContentHash.hpp>
#include <vix/env/Get.hpp>
#include <vix/env/Legacy.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>

#ifndef _WIN32
#include <signal.h>
#endif

namespace vix::commands::RunCommand::detail
{
#ifndef VIX_CLI_VERSION
#define VIX_CLI_VERSION "dev"
#endif
  namespace process = vix::cli::commands::helpers;
  namespace text = vix::cli::commands::helpers;

  using namespace vix::cli::style;
  using vix::cli::style::error;

  namespace
  {
    /**
     * @brief Return the preferred compiler executable for direct script mode.
     */
    std::string choose_cxx_compiler()
    {
      if (const auto selected = vix::env::get("CXX"); selected && !selected.value().empty())
        return selected.value();

#ifdef _WIN32
      return "g++";
#else
      return "c++";
#endif
    }

    fs::path absolute_path_preserving_filename(const fs::path &path)
    {
      std::error_code ec;

      const fs::path absolute =
          fs::absolute(path, ec);

      if (ec)
        return path.lexically_normal();

      const fs::path parent =
          absolute.parent_path();

      if (parent.empty())
        return absolute.lexically_normal();

      ec.clear();

      const fs::path resolvedParent =
          fs::weakly_canonical(parent, ec);

      if (!ec)
      {
        return (
                   resolvedParent /
                   absolute.filename())
            .lexically_normal();
      }

      return absolute.lexically_normal();
    }

    std::string resolve_executable_path(const std::string &exe)
    {
      if (exe.empty())
        return exe;
      const fs::path exePath{exe};
      if (const auto resolved = vix::cli::util::resolve_executable_on_path(exePath))
        return resolved->string();
      if (exePath.is_absolute() || exe.find('/') != std::string::npos
#ifdef _WIN32
          || exe.find('\\') != std::string::npos
#endif
      )
        return absolute_path_preserving_filename(exePath).string();
      return exe;
    }

    /**
     * @brief Return the executable suffix for the current platform.
     */
    std::string executable_suffix()
    {
#ifdef _WIN32
      return ".exe";
#else
      return "";
#endif
    }

    bool direct_perf_trace_enabled()
    {
      const char *value = vix::env::legacy::getenv("VIX_PERF_TRACE");
      return value && std::string(value) == "1";
    }

    void direct_perf_trace(const char *stage,
                           std::chrono::steady_clock::time_point started)
    {
      if (!direct_perf_trace_enabled())
        return;

      const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - started);
      std::cerr << "[vix-perf] " << stage << "="
                << static_cast<double>(elapsed.count()) / 1000.0 << "ms\n";
    }

#ifndef _WIN32
    bool is_user_interrupt_result(const LiveRunResult &result) noexcept
    {
      return result.userInterrupted;
    }
#else
    bool is_user_interrupt_result(const LiveRunResult &result) noexcept
    {
      return result.userInterrupted;
    }
#endif

    /**
     * @brief Return a filesystem-safe executable name.
     */
    std::string sanitize_exe_name(std::string s)
    {
      if (s.empty())
        return "script";

      for (char &c : s)
      {
        const unsigned char uc = static_cast<unsigned char>(c);
        const bool ok =
            (uc >= 'a' && uc <= 'z') ||
            (uc >= 'A' && uc <= 'Z') ||
            (uc >= '0' && uc <= '9') ||
            c == '_' || c == '-';

        if (!ok)
          c = '_';
      }

      return s;
    }

    /**
     * @brief Read a file into memory, or return an empty string on failure.
     */
    std::string read_file_or_empty(const fs::path &p)
    {
      std::ifstream ifs(p, std::ios::binary);
      if (!ifs)
        return {};

      std::ostringstream oss;
      oss << ifs.rdbuf();
      return oss.str();
    }

    /**
     * @brief 64-bit FNV-1a hash.
     */
    std::uint64_t fnv1a_64(const std::string &input)
    {
      constexpr std::uint64_t offset = 14695981039346656037ull;
      constexpr std::uint64_t prime = 1099511628211ull;

      std::uint64_t h = offset;
      for (char ch : input)
      {
        const auto c = static_cast<unsigned char>(ch);
        h ^= static_cast<std::uint64_t>(c);
        h *= prime;
      }

      return h;
    }

    /**
     * @brief Convert a u64 value to fixed lowercase hex.
     */
    std::string hex_u64(std::uint64_t value)
    {
      static constexpr char digits[] = "0123456789abcdef";
      std::string out(16, '0');

      for (int i = 15; i >= 0; --i)
      {
        out[static_cast<std::size_t>(i)] = digits[value & 0xF];
        value >>= 4u;
      }

      return out;
    }

    /**
     * @brief Compute a stable content hash for the script source.
     */
    std::string file_content_hash_hex(const fs::path &p)
    {
      return hex_u64(fnv1a_64(read_file_or_empty(p)));
    }

    bool script_contains(const fs::path &p, std::string_view needle)
    {
      const std::string text = read_file_or_empty(p);
      return text.find(needle) != std::string::npos;
    }

    std::optional<fs::path> find_installed_vix_module_lib(const std::string &name)
    {
      std::vector<fs::path> prefixes;
      std::error_code ec;

      const char *home = vix::env::legacy::getenv(
#ifdef _WIN32
          "USERPROFILE"
#else
          "HOME"
#endif
      );

      if (home && *home)
        prefixes.push_back(fs::path(home) / ".vix" / "lib");

      prefixes.emplace_back("/usr/local/lib");
      prefixes.emplace_back("/usr/lib");

      for (const auto &prefix : prefixes)
      {
        const fs::path p = prefix / ("libvix_" + name + ".a");
        ec.clear();
        if (fs::exists(p, ec) && !ec)
          return p;
      }

      return std::nullopt;
    }

    void append_module_once(std::vector<std::string> &modules, const std::string &name)
    {
      if (std::find(modules.begin(), modules.end(), name) == modules.end())
        modules.push_back(name);
    }

    std::vector<fs::path> find_vix_direct_module_libs(const fs::path &scriptPath)
    {
      std::vector<std::string> modules;

      append_module_once(modules, "io");
      append_module_once(modules, "log");
      append_module_once(modules, "utils");
      append_module_once(modules, "error");

      if (script_contains(scriptPath, "<vix/fs") ||
          script_contains(scriptPath, "\"vix/fs"))
      {
        append_module_once(modules, "fs");
        append_module_once(modules, "path");
      }

      if (script_contains(scriptPath, "<vix/path") ||
          script_contains(scriptPath, "\"vix/path"))
      {
        append_module_once(modules, "path");
      }

      if (script_contains(scriptPath, "<vix/env") ||
          script_contains(scriptPath, "\"vix/env"))
      {
        append_module_once(modules, "env");
        append_module_once(modules, "path");
      }

      if (script_contains(scriptPath, "<vix/os") ||
          script_contains(scriptPath, "\"vix/os"))
      {
        append_module_once(modules, "os");
        append_module_once(modules, "path");
      }

      std::vector<fs::path> libs;
      for (const auto &module : modules)
      {
        if (const auto lib = find_installed_vix_module_lib(module))
          libs.push_back(*lib);
      }

      return libs;
    }

    void sort_unique(std::vector<std::string> &values)
    {
      std::sort(values.begin(), values.end());
      values.erase(std::unique(values.begin(), values.end()), values.end());
    }

    /**
     * @brief Return true when the file exists.
     */
    bool file_exists(const fs::path &p)
    {
      std::error_code ec;
      return fs::exists(p, ec) && !ec;
    }

    /**
     * @brief Return the file mtime in nanoseconds, or 0 on failure.
     */
    std::uint64_t file_mtime_ns_local(const fs::path &p)
    {
      std::error_code ec;
      return file_mtime_ns(p, ec);
    }

    /**
     * @brief Return the current Vix version string used by cache fingerprints.
     */
    std::string vix_version_string()
    {
      return VIX_CLI_VERSION;
    }

    /**
     * @brief Run a compiler query and return a trimmed result.
     */
    std::string compiler_query(const std::string &compiler, const std::vector<std::string> &args, const fs::path &workingDirectory, bool &cancelled)
    {
      vix::engine::InterruptionScope signals(true);
      if (!signals.valid()) return "unknown";
      vix::engine::process::Command command;
      command.argv.push_back(compiler); command.argv.insert(command.argv.end(), args.begin(), args.end());
      command.workingDirectory = workingDirectory;
      command.environment.emplace_back("LC_ALL", "C");
      vix::engine::process::ObservationOptions options;
      options.standardInput = std::string_view{}; options.ownProcessGroup = true; options.retireDescendantsOnExit = true;
      options.retainedBytes = 1024 * 1024; options.timeout = std::chrono::seconds{15};
      options.stopContext = &signals;
      options.pollStop = [](void *context) noexcept { return static_cast<vix::engine::InterruptionScope *>(context)->signal() != 0; };
      const auto observed = vix::engine::process::observe(command, options);
      cancelled = cancelled || observed.interrupted || signals.signal() != 0;
      if (!observed.started || observed.exitCode != 0 || observed.timedOut || observed.interrupted ||
          !observed.captureComplete || !observed.evidenceComplete || !observed.inputComplete) return "unknown";
      std::string result = observed.stdoutEvidence;
      while (!result.empty() && (result.back() == '\n' || result.back() == '\r' || result.back() == ' ' || result.back() == '\t')) result.pop_back();
      return result.empty() ? "unknown" : result;
    }

    bool direct_compiler_queries_enabled(const Options &opt)
    {
      return opt.compilerFingerprint == "strict";
    }

    /**
     * @brief Return the compiler version used by direct script mode.
     */
    std::string compiler_version_string(
        [[maybe_unused]] const std::string &compiler,
        [[maybe_unused]] const Options &opt, [[maybe_unused]] const fs::path &workingDirectory, [[maybe_unused]] bool &cancelled)
    {
#ifdef _WIN32
      return "unknown";
#else
      if (!direct_compiler_queries_enabled(opt))
      {
        std::error_code ec;
        const fs::path resolved = fs::weakly_canonical(compiler, ec);
        if (ec)
          return "unresolved:" + compiler;
        const auto size = fs::file_size(resolved, ec);
        if (ec)
          return "unreadable:" + resolved.string();
        const auto modified = fs::last_write_time(resolved, ec);
        if (ec)
          return "unreadable:" + resolved.string();
        return resolved.string() + ":" + std::to_string(size) + ":" +
               vix::cli::util::file_time_ticks_decimal(modified);
      }
      return compiler_query(compiler, {"-dumpfullversion", "-dumpversion"}, workingDirectory, cancelled);
#endif
    }

    /**
     * @brief Return the compiler target triple used by direct script mode.
     */
    std::string compiler_target_triple(
        [[maybe_unused]] const std::string &compiler,
        [[maybe_unused]] const Options &opt, [[maybe_unused]] const fs::path &workingDirectory, [[maybe_unused]] bool &cancelled)
    {
#ifdef _WIN32
      return "windows";
#else
      if (!direct_compiler_queries_enabled(opt))
        return "native";
      return compiler_query(compiler, {"-dumpmachine"}, workingDirectory, cancelled);
#endif
    }

    /**
     * @brief Detect the effective C++ standard used by direct script mode.
     */
    std::string detect_cpp_standard(const ScriptProbeResult &probe,
                                    const Options &opt)
    {
      for (auto it = opt.compilerArgs.rbegin(); it != opt.compilerArgs.rend(); ++it)
        if (it->rfind("-std=", 0) == 0)
          return it->substr(5);
      for (const auto &compileOption : probe.compileOpts)
      {
        if (compileOption.rfind("-std=", 0) == 0)
          return compileOption.substr(5);
      }

      return "c++20";
    }

    /**
     * @brief Return the logical build mode for direct script mode.
     */
    std::string direct_build_mode_string(const Options &opt)
    {
      std::ostringstream oss;

      oss << "direct";
      oss << ";profile=" << (opt.preset == "release" ? "release" : "debug");
      oss << ";san=" << text::bool01(want_any_sanitizer(opt.diagnosticMode));

      oss << ";san_mode=" << sanitizer_mode_string(opt.diagnosticMode);
      return oss.str();
    }

    /**
     * @brief Add a stable vector block to a fingerprint stream.
     */
    void append_fingerprint_list(
        std::ostringstream &oss,
        const char *name,
        const std::vector<std::string> &values)
    {
      oss << name << ".count=" << values.size() << "\n";

      for (const auto &value : values)
        oss << name << "[]=" << value << "\n";
    }

    /**
     * @brief Create a cheap fingerprint for one filesystem path.
     */
    std::string path_fingerprint(const fs::path &p)
    {
      std::error_code ec;
      const fs::path abs = vix::engine::normalize_dependency_path(fs::absolute(p, ec));

      const auto mtime = file_mtime_ns_local(abs);

      ec.clear();
      const auto size = fs::is_regular_file(abs, ec) && !ec
                            ? file_size_u64(abs, ec)
                            : 0ull;

      std::ostringstream oss;
      oss << abs.string() << "|mtime=" << mtime << "|size=" << size;
      return oss.str();
    }

    std::string header_content_fingerprint(const fs::path &p)
    {
      std::error_code ec;
      const fs::path abs = vix::engine::normalize_dependency_path(fs::absolute(p, ec));
      const auto identity = ec ? std::nullopt
                               : vix::engine::ObjectCache::file_content_identity(abs);
      return abs.string() + "|content=" + identity.value_or("unavailable");
    }

    bool header_fingerprints_available(const std::vector<std::string> &fingerprints)
    {
      return std::none_of(fingerprints.begin(), fingerprints.end(), [](const auto &fingerprint)
                          { return fingerprint == "compiler-dependency-file-missing" ||
                                   fingerprint.ends_with("|content=unavailable"); });
    }

    std::vector<std::string> collect_direct_header_fingerprints(const fs::path &cppPath,
                                                                const fs::path &depfilePath)
    {
      const auto depfile = vix::engine::read_dependency_file(depfilePath);
      const fs::path source = vix::engine::normalize_dependency_path(fs::absolute(cppPath));
      if (!depfile || !depfile->valid() || !depfile->has_dependency(source))
        return {"compiler-dependency-file-missing"};

      std::vector<std::string> out;
      for (const fs::path &path : depfile->dependencies)
      {
        std::error_code ec;
        const fs::path absolute =
            vix::engine::normalize_dependency_path(fs::absolute(path.is_absolute() ? path : cppPath.parent_path() / path, ec));
        if (ec || absolute == source)
          continue;
        out.push_back(header_content_fingerprint(absolute));
      }

      std::sort(out.begin(), out.end());
      out.erase(std::unique(out.begin(), out.end()), out.end());
      return out;
    }

    /**
     * @brief Collect fingerprints for known dependency paths.
     */
    std::vector<std::string> collect_dep_fingerprints(const ScriptProbeResult &probe)
    {
      std::vector<std::string> out;

      for (const auto &p : probe.compiledDepPaths)
        out.push_back(path_fingerprint(p));

      std::sort(out.begin(), out.end());
      return out;
    }

    /**
     * @brief Collect header fingerprints from header-only dependency include roots.
     */
    std::vector<std::string> collect_header_fingerprints(const ScriptProbeResult &probe)
    {
      std::vector<std::string> out;

      for (const auto &root : probe.headerOnlyDepIncludeDirs)
      {
        std::error_code ec;
        if (!fs::exists(root, ec) || ec)
          continue;

        for (auto it = fs::recursive_directory_iterator(
                 root,
                 fs::directory_options::skip_permission_denied,
                 ec);
             !ec && it != fs::recursive_directory_iterator();
             ++it)
        {
          if (!it->is_regular_file())
            continue;

          const auto ext = it->path().extension().string();
          if (ext == ".h" ||
              ext == ".hpp" ||
              ext == ".hh" ||
              ext == ".hxx" ||
              ext == ".ipp")
          {
            out.push_back(header_content_fingerprint(it->path()));
          }
        }
      }

      std::sort(out.begin(), out.end());
      return out;
    }

    /**
     * @brief Build the full deterministic fingerprint for a direct script build.
     */
    DirectBuildFingerprint make_direct_build_fingerprint(
        const fs::path &cppPath,
        const ScriptProbeResult &probe,
        const Options &opt)
    {
      const fs::path abs = vix::engine::normalize_dependency_path(fs::absolute(cppPath));
      const std::string compiler = resolve_executable_path(choose_cxx_compiler());

      DirectBuildFingerprint fp{};
      fp.formatVersion = "8";
      fp.vixVersion = vix_version_string();

      fp.compilerPath = compiler;
      auto tools = std::make_shared<vix::engine::native::NativeBuildInputSnapshot>();
      auto toolObservations = std::make_shared<std::map<fs::path, std::string>>();
      vix::engine::InputFingerprintSession toolFingerprints;
      const bool nativeWitnesses = toolFingerprints.file_observation_identity(compiler).has_value();
      const auto compilerIdentity = vix::cli::build::executable_file_identity(compiler,
          abs.parent_path(), nullptr, &toolFingerprints, nativeWitnesses ? toolObservations.get() : nullptr);
      if (compilerIdentity.starts_with("unresolved:") || compilerIdentity.starts_with("unreadable:") ||
          compilerIdentity.starts_with("unstable-or-unreadable-tool:")) tools->linkerSelectionsComplete = false;
      fp.compilerEnvironment.push_back("compiler_file=" + compilerIdentity);
      if (!nativeWitnesses)
      {
        const auto content = toolFingerprints.compute_input_hash(compiler, {});
        if (content) tools->files.emplace(compiler, *content); else tools->linkerSelectionsComplete = false;
      }
      fp.compilerVersion = compiler_version_string(compiler, opt, abs.parent_path(), fp.toolPreparationCancelled);
      fp.targetTriple = fp.toolPreparationCancelled ? "unknown" : compiler_target_triple(compiler, opt, abs.parent_path(), fp.toolPreparationCancelled);
#ifndef _WIN32
      if (!fp.toolPreparationCancelled)
      {
        vix::engine::InterruptionScope signals(true);
        if (!signals.valid()) tools->linkerSelectionsComplete = false;
        else
        {
          vix::engine::process::ObservationOptions observation;
          observation.stopContext = &signals;
          observation.pollStop = [](void *context) noexcept { return static_cast<vix::engine::InterruptionScope *>(context)->signal() != 0; };
          const auto state = get_direct_scripts_cache_root(opt.localCache) / "toolchain-identities" /
              vix::engine::sha256_hex(std::to_string(compiler.size()) + ":" + compiler + abs.parent_path().string());
          const auto facts = vix::engine::native::native_toolchain_identity(abs.parent_path(), compiler,
              &observation, vix::engine::native::NativeLanguage::cxx, nullptr, state, &toolFingerprints,
              vix::engine::native::NativeToolchainProbeMode::compiler_only);
          if (facts.compilerFamily == "unknown" || facts.predefinedMacrosIdentity.empty())
            tools->linkerSelectionsComplete = false;
          else
          {
            // Reuse the facts already observed by Engine. The retired optional
            // query mode must not replace an observed cross target with native.
            fp.compilerVersion = facts.compilerVersion;
            fp.targetTriple = facts.compilerTarget;
            fp.compilerEnvironment.push_back("compiler_predefines=" + facts.predefinedMacrosIdentity);
          }
          fp.toolPreparationCancelled = signals.signal() != 0;
        }
      }
#endif

      fp.cppStandard = detect_cpp_standard(probe, opt);
      fp.buildMode = direct_build_mode_string(opt);

      fp.scriptPath = abs.string();
      fp.scriptContentHash = file_content_hash_hex(abs);
      fp.scriptMtimeNs = file_mtime_ns_local(abs);

      fp.includeDirs = probe.includeDirs;
      fp.systemIncludeDirs = probe.systemIncludeDirs;
      fp.defines = probe.defines;
      fp.compileOpts = vix::cli::build::resolve_gnu_compilation_policy(
          opt.preset == "release" ? "release" : "debug", opt.diagnosticMode).compileOptions;
      fp.compileOpts.insert(fp.compileOpts.end(), probe.compileOpts.begin(),
                            probe.compileOpts.end());
      fp.explicitCompilerArgs = opt.compilerArgs;

      fp.libDirs = probe.libDirs;
      fp.libs = probe.libs;
      fp.linkOpts = probe.linkOpts;
      fp.explicitLinkerArgs = opt.linkerArgs;
      for (const char *name : {"PATH", "CPATH", "CPLUS_INCLUDE_PATH",
                               "C_INCLUDE_PATH", "LIBRARY_PATH",
                               "COMPILER_PATH", "GCC_EXEC_PREFIX"})
      {
        const char *value = vix::env::legacy::getenv(name);
        fp.compilerEnvironment.emplace_back(std::string{name} + "=" +
                                            (value ? value : ""));
      }
      // Match the actual direct driver's order, including transitive options.
      std::vector<std::string> toolOptions = probe.compileOpts;
      toolOptions.insert(toolOptions.end(), opt.compilerArgs.begin(), opt.compilerArgs.end());
      toolOptions.insert(toolOptions.end(), opt.linkerArgs.begin(), opt.linkerArgs.end());
      toolOptions.insert(toolOptions.end(), probe.linkOpts.begin(), probe.linkOpts.end());
      std::string linkerSelection;
      for (const auto &option : toolOptions) if (option.starts_with("-fuse-ld=")) linkerSelection = option.substr(9);
      const auto compilerTarget = fp.targetTriple != "native" && fp.targetTriple != "windows" ? fp.targetTriple : std::string{};
      std::string linkerIdentity{"unresolved-compiler-linker"};
      if (!fp.toolPreparationCancelled)
      {
        vix::engine::InterruptionScope signals(true);
        vix::engine::process::ObservationOptions observation;
        observation.stopContext = &signals;
        observation.pollStop = [](void *context) noexcept { return static_cast<vix::engine::InterruptionScope *>(context)->signal() != 0; };
        if (signals.valid()) linkerIdentity = vix::cli::build::linker_file_identity(fp.compilerPath, linkerSelection, toolOptions,
            &observation, abs.parent_path(), nullptr, &toolFingerprints, nativeWitnesses ? toolObservations.get() : nullptr, true,
            compilerTarget, vix::engine::LinkerIdentityEvidence::driver_command);
        else tools->linkerSelectionsComplete = false;
        fp.toolPreparationCancelled = signals.signal() != 0;
      }
      fp.compilerEnvironment.push_back("linker_file=" + linkerIdentity);
#ifndef _WIN32
      vix::engine::native::NativeBuildInputSnapshot::LinkerSelection selectedTool;
      selectedTool.compiler = compiler; selectedTool.selection = linkerSelection;
      selectedTool.searchOptions = std::move(toolOptions); selectedTool.workingDirectory = abs.parent_path();
      selectedTool.identity = linkerIdentity; selectedTool.compilerTarget = compilerTarget;
      selectedTool.evidence = vix::engine::LinkerIdentityEvidence::driver_command;
      tools->linkerSelections.push_back(std::move(selectedTool));
#endif
      tools->toolFileObservations = std::move(toolObservations);
      fp.toolInputs = std::move(tools);

      fp.depFingerprints = collect_dep_fingerprints(probe);
      if (probe.sdkUsage)
      {
        fp.depFingerprints.push_back("native-sdk:" +
            probe.sdkUsage->prefix.string() + ":" +
            probe.sdkUsage->fingerprint);
      }
      else if (probe.usesVixRuntime)
      {
        for (const auto &lib : find_vix_direct_module_libs(abs))
          fp.depFingerprints.push_back(path_fingerprint(lib));
      }
      const auto dependencyHeaders = collect_header_fingerprints(probe);
      fp.headerFingerprints.insert(
          fp.headerFingerprints.end(),
          dependencyHeaders.begin(),
          dependencyHeaders.end());

      // These lists are compiler and linker arguments. Their order, and even
      // repeated entries, can affect the resulting artifact.
      sort_unique(fp.depFingerprints);
      sort_unique(fp.headerFingerprints);

      return fp;
    }

    /**
     * @brief Serialize a direct build fingerprint in a stable text format.
     */
    std::string serialize_direct_build_fingerprint(const DirectBuildFingerprint &fp)
    {
      std::ostringstream oss;

      oss << "format_version=" << fp.formatVersion << "\n";
      oss << "vix_version=" << fp.vixVersion << "\n";

      oss << "compiler_path=" << fp.compilerPath << "\n";
      oss << "compiler_version=" << fp.compilerVersion << "\n";
      oss << "target_triple=" << fp.targetTriple << "\n";

      oss << "cpp_standard=" << fp.cppStandard << "\n";
      oss << "build_mode=" << fp.buildMode << "\n";

      oss << "script_path=" << fp.scriptPath << "\n";
      oss << "script_content_hash=" << fp.scriptContentHash << "\n";

      append_fingerprint_list(oss, "include_dirs", fp.includeDirs);
      append_fingerprint_list(oss, "system_include_dirs", fp.systemIncludeDirs);
      append_fingerprint_list(oss, "defines", fp.defines);
      append_fingerprint_list(oss, "compile_opts", fp.compileOpts);
      append_fingerprint_list(oss, "explicit_compiler_args", fp.explicitCompilerArgs);

      append_fingerprint_list(oss, "lib_dirs", fp.libDirs);
      append_fingerprint_list(oss, "libs", fp.libs);
      append_fingerprint_list(oss, "link_opts", fp.linkOpts);
      append_fingerprint_list(oss, "explicit_linker_args", fp.explicitLinkerArgs);
      append_fingerprint_list(oss, "compiler_environment", fp.compilerEnvironment);

      append_fingerprint_list(oss, "dep_fingerprints", fp.depFingerprints);
      append_fingerprint_list(oss, "header_fingerprints", fp.headerFingerprints);

      return oss.str();
    }

    /**
     * @brief Return the cache key derived from a direct build fingerprint.
     */
    std::string direct_build_fingerprint_cache_key(const DirectBuildFingerprint &fp)
    {
      DirectBuildFingerprint configuration = fp;
      configuration.scriptContentHash.clear();
      configuration.headerFingerprints.clear();
      return hex_u64(fnv1a_64(serialize_direct_build_fingerprint(configuration)));
    }

    /**
     * @brief Serialize a direct script cache metadata buffer.
     */
    std::string make_direct_cache_meta(
        const fs::path &scriptPath,
        const DirectScriptPlan &plan)
    {
      std::ostringstream oss;

      oss << "script=" << scriptPath.string() << "\n";
      oss << "script_mtime_ns=" << plan.fingerprint.scriptMtimeNs << "\n";
      oss << "script_content_hash=" << plan.fingerprint.scriptContentHash << "\n";
      oss << "cache_key=" << plan.cacheKey << "\n";

      oss << "vix_version=" << plan.fingerprint.vixVersion << "\n";
      oss << "compiler_path=" << plan.fingerprint.compilerPath << "\n";
      oss << "compiler_version=" << plan.fingerprint.compilerVersion << "\n";
      oss << "target_triple=" << plan.fingerprint.targetTriple << "\n";
      oss << "cpp_standard=" << plan.fingerprint.cppStandard << "\n";
      oss << "build_mode=" << plan.fingerprint.buildMode << "\n";

      oss << "compile_cmd=" << plan.compileCmd << "\n";
      oss << "run_cmd=" << plan.runCmd << "\n";

      oss << "\n[fingerprint]\n";
      oss << serialize_direct_build_fingerprint(plan.fingerprint);

      return oss.str();
    }

    /**
     * @brief Return whether the direct cache metadata matches the current script content.
     */
    std::string meta_value(const std::string &meta, std::string_view key)
    {
      const std::string prefix = std::string(key) + "=";
      const std::size_t start = meta.find(prefix);
      if (start == std::string::npos)
        return {};

      const std::size_t valueStart = start + prefix.size();
      const std::size_t end = meta.find('\n', valueStart);
      return meta.substr(
          valueStart,
          end == std::string::npos ? std::string::npos : end - valueStart);
    }

    std::string fingerprint_section(const std::string &meta)
    {
      const std::string marker = "\n[fingerprint]\n";
      const std::size_t pos = meta.find(marker);
      if (pos == std::string::npos)
        return {};

      return meta.substr(pos + marker.size());
    }

    std::string make_direct_failure_meta(
        const DirectScriptPlan &plan,
        int exitCode)
    {
      std::ostringstream oss;

      oss << "status=failed\n";
      oss << "exit_code=" << exitCode << "\n";
      oss << make_direct_cache_meta(
          plan.scriptPath,
          plan);

      return oss.str();
    }

    int cached_failure_exit_code(
        const std::string &meta)
    {
      const std::string value =
          meta_value(meta, "exit_code");

      if (value.empty())
        return 1;

      char *end = nullptr;

      const long parsed =
          std::strtol(
              value.c_str(),
              &end,
              10);

      if (end == value.c_str() ||
          end == nullptr ||
          *end != '\0' ||
          parsed <= 0 ||
          parsed > 255)
      {
        return 1;
      }

      return static_cast<int>(parsed);
    }

    bool load_direct_failure_cache(
        const DirectScriptPlan &plan,
        DirectScriptCacheState &cache)
    {
      if (!file_exists(cache.failureMetaFile))
        return false;

      if (!file_exists(cache.stdoutLogPath) ||
          !file_exists(cache.stderrLogPath))
      {
        return false;
      }

      const std::string meta =
          text::read_text_file_or_empty(
              cache.failureMetaFile);

      if (meta.empty())
        return false;

      if (meta_value(meta, "status") != "failed")
        return false;

      if (meta_value(meta, "cache_key") !=
          plan.cacheKey)
      {
        return false;
      }

      if (meta_value(meta, "script_content_hash") !=
          plan.fingerprint.scriptContentHash)
      {
        return false;
      }

      const std::string cachedFingerprint =
          fingerprint_section(meta);

      const std::string currentFingerprint =
          serialize_direct_build_fingerprint(
              plan.fingerprint);

      if (cachedFingerprint.empty() ||
          cachedFingerprint != currentFingerprint)
      {
        return false;
      }

      cache.cachedFailure = true;
      cache.cachedFailureExitCode =
          cached_failure_exit_code(meta);

      return true;
    }

    std::map<std::string, std::string> parse_key_value_lines(const std::string &text)
    {
      std::map<std::string, std::string> out;
      std::istringstream stream{text};
      std::string line;

      while (std::getline(stream, line))
      {
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos)
          continue;

        out[line.substr(0, eq)] = line.substr(eq + 1);
      }

      return out;
    }

    std::string first_fingerprint_difference(
        const std::string &cached,
        const std::string &current)
    {
      const auto cachedMap = parse_key_value_lines(cached);
      const auto currentMap = parse_key_value_lines(current);

      for (const auto &[key, currentValue] : currentMap)
      {
        const auto it = cachedMap.find(key);
        if (it == cachedMap.end())
          return key + " added";
        if (it->second != currentValue)
          return key + " changed";
      }

      for (const auto &[key, cachedValue] : cachedMap)
      {
        (void)cachedValue;
        if (currentMap.find(key) == currentMap.end())
          return key + " removed";
      }

      return "fingerprint changed";
    }

    std::string direct_cache_rebuild_reason(
        const DirectScriptPlan &plan,
        const DirectScriptCacheState &cache)
    {
      if (!file_exists(plan.scriptPath))
        return "source file missing";

      if (!header_fingerprints_available(plan.fingerprint.headerFingerprints))
        return "compiler dependency missing or unreadable";

      if (!file_exists(plan.binaryPath))
        return "binary missing";

      if (!file_exists(cache.metaFile))
        return "metadata missing";

      const std::string meta = text::read_text_file_or_empty(cache.metaFile);
      if (meta.empty())
        return "metadata empty";

      const std::string wantKey = "cache_key=" + plan.cacheKey + "\n";
      if (meta.find(wantKey) == std::string::npos)
        return "cache key changed";

      const std::string wantContentHash =
          "script_content_hash=" + file_content_hash_hex(plan.scriptPath) + "\n";
      if (meta.find(wantContentHash) == std::string::npos)
        return "source content hash changed";

      const std::string cachedFingerprint = fingerprint_section(meta);
      const std::string currentFingerprint =
          serialize_direct_build_fingerprint(plan.fingerprint);

      if (cachedFingerprint.empty())
        return "fingerprint metadata missing";

      if (cachedFingerprint != currentFingerprint)
        return first_fingerprint_difference(cachedFingerprint, currentFingerprint);

      return {};
    }

    bool trace_direct_cache_enabled(const Options &opt)
    {
      if (opt.verbose)
        return true;

      return opt.traceCache;
    }

    std::string yes_no(bool value)
    {
      return value ? "yes" : "no";
    }

    void print_direct_cache_trace(
        const Options &opt,
        const DirectScriptPlan &plan,
        const DirectScriptCacheState &cache)
    {
      if (!trace_direct_cache_enabled(opt))
        return;

      const bool binaryExists =
          file_exists(plan.binaryPath);

      const fs::path activeMetaFile =
          cache.cachedFailure
              ? cache.failureMetaFile
              : cache.metaFile;

      const bool metadataExists =
          file_exists(activeMetaFile);

      std::string meta;

      if (metadataExists)
      {
        meta =
            text::read_text_file_or_empty(
                activeMetaFile);
      }

      const bool keyMatch =
          !meta.empty() && meta_value(meta, "cache_key") == plan.cacheKey;
      const bool mtimeMatch =
          !meta.empty() &&
          meta_value(meta, "script_mtime_ns") ==
              std::to_string(file_mtime_ns_local(plan.scriptPath));
      const bool hashMatch =
          !meta.empty() &&
          meta_value(meta, "script_content_hash") ==
              file_content_hash_hex(plan.scriptPath);
      const bool fingerprintMatch =
          !meta.empty() &&
          fingerprint_section(meta) ==
              serialize_direct_build_fingerprint(plan.fingerprint);

      std::string optimization;
      std::string optimizationOrigin = "profile";
      bool ndebug = false;
      bool debugInformation = false;
      const auto inspect = [&](const std::vector<std::string> &options,
                               std::string_view origin)
      {
        for (const auto &option : options)
        {
          if (option.rfind("-O", 0) == 0)
          {
            optimization = option;
            optimizationOrigin = origin;
          }
          if (option == "-DNDEBUG" || option.rfind("-DNDEBUG=", 0) == 0)
            ndebug = true;
          else if (option == "-UNDEBUG")
            ndebug = false;
          if (option == "-g0") debugInformation = false;
          else if (option == "-g" || option.rfind("-g", 0) == 0)
            debugInformation = true;
        }
      };
      inspect(plan.fingerprint.compileOpts, "profile or sanitizer");
      inspect(plan.fingerprint.explicitCompilerArgs, "CLI");
      const char *sanitizer =
          opt.diagnosticMode == DiagnosticMode::Address ? "Address"
          : opt.diagnosticMode == DiagnosticMode::Undefined ? "Undefined"
          : opt.diagnosticMode == DiagnosticMode::Thread ? "Thread"
          : opt.diagnosticMode == DiagnosticMode::AddressUndefined ? "Address + Undefined"
                                                          : "none";
      std::string linker = "compiler default";
      for (const auto &option : opt.linkerArgs)
        if (option.rfind("-fuse-ld=", 0) == 0)
          linker = option.substr(sizeof("-fuse-ld=") - 1) + " (CLI)";
      std::cerr << "build configuration:\n"
                << "  compiler: " << plan.fingerprint.compilerPath << "\n"
                << "  compiler identity: " << plan.fingerprint.compilerVersion << "\n"
                << "  target: " << plan.fingerprint.targetTriple << "\n"
                << "  profile: " << (opt.preset == "release" ? "Release" : "Debug") << "\n"
                << "  standard: " << plan.fingerprint.cppStandard << "\n"
                << "  optimization: " << optimization << " (" << optimizationOrigin << ")\n"
                << "  NDEBUG: " << (ndebug ? "enabled" : "disabled") << "\n"
                << "  debug information: " << (debugInformation ? "enabled" : "disabled") << "\n"
                << "  sanitizer: " << sanitizer << "\n"
                << "  linker: " << linker << "\n";
      std::cerr << "script strategy: direct\n";
      std::cerr << "cache key: " << plan.cacheKey << "\n";
      std::cerr << "cache dir: " << plan.cacheDir.string() << "\n";
      std::cerr << "binary exists: " << yes_no(binaryExists) << "\n";
      std::cerr << (cache.cachedFailure ? "failure metadata exists: " : "metadata exists: ") << yes_no(metadataExists) << "\n";
      std::cerr << "cached failure: " << yes_no(cache.cachedFailure) << "\n";
      std::cerr << "cache key match: " << yes_no(keyMatch) << "\n";
      std::cerr << "source mtime match: " << yes_no(mtimeMatch) << "\n";
      std::cerr << "source content hash match: " << yes_no(hashMatch) << "\n";
      std::cerr << "fingerprint match: " << yes_no(fingerprintMatch) << "\n";
      std::cerr << "direct PCH: ";
      if (const auto pch = find_vix_pch())
        std::cerr << pch->string() << "\n";
      else
        std::cerr << "unavailable\n";
      std::cerr << "rebuild reason: "
                << (cache.rebuildReason.empty() ? "cache hit" : cache.rebuildReason)
                << "\n";
    }

    /**
     * @brief Build the compile command for the direct path.
     */
    std::vector<std::string> make_direct_compile_argv(const Options &opt,
                                                      const DirectScriptPlan &plan)
    {
      std::vector<std::string> argv{plan.fingerprint.compilerPath, plan.scriptPath.string(), "-o",
                                    plan.pendingBinaryPath.string()};
      argv.insert(argv.end(), {"-MD", "-MF", plan.pendingDependenciesPath.string()});

      bool hasStd = false;
      for (const auto &compileOpt : plan.probe.compileOpts)
      {
        if (compileOpt.rfind("-std=", 0) == 0)
        {
          hasStd = true;
          break;
        }
      }

      if (!hasStd)
        argv.push_back("-std=c++20");

      const auto compilationPolicy =
          vix::cli::build::resolve_gnu_compilation_policy(
              opt.preset == "release" ? "release" : "debug", opt.diagnosticMode);
      argv.insert(argv.end(), compilationPolicy.compileOptions.begin(),
                  compilationPolicy.compileOptions.end());

      // --- Vix runtime fast path ---
      // If vix is installed (~/.vix/include + ~/.vix/lib/libvix.a), link directly
      // without going through CMake. If a PCH exists, use it to skip reparsing
      // all Vix headers on every compile.
      if (plan.probe.sdkUsage)
      {
        // The selected SDK supplies the complete available archive set. The
        // linker extracts only referenced members; no source include scan
        // decides which component is available.
      }
      else if (plan.probe.usesVixRuntime)
      {
        if (const auto incDir = find_vix_include_dir())
          argv.push_back("-I" + incDir->string());

        if (const auto pch = find_vix_pch())
        {
          argv.push_back("-include-pch");
          argv.push_back(pch->string());
        }

        if (const auto vixLib = find_vix_lib())
        {
          argv.push_back(vixLib->string());
        }
        else
        {
          const auto libs = find_vix_direct_module_libs(plan.scriptPath);
          if (!libs.empty())
          {
#ifndef __APPLE__
            argv.push_back("-Wl,--start-group");
#endif
            for (const auto &moduleLib : libs)
              argv.push_back(moduleLib.string());
#ifndef __APPLE__
            argv.push_back("-Wl,--end-group");
#endif
          }
        }

        argv.insert(argv.end(), {"-lspdlog", "-lfmt", "-pthread", "-ldl"});
#ifdef __APPLE__
        argv.insert(argv.end(), {"-framework", "CoreFoundation"});
#endif
      }

      for (const auto &inc : plan.probe.includeDirs)
        argv.push_back("-I" + inc);

      for (const auto &inc : plan.probe.systemIncludeDirs)
      {
        argv.push_back("-isystem");
        argv.push_back(inc);
      }

      if (plan.probe.sdkUsage)
        argv.push_back("-I" +
            (plan.probe.sdkUsage->prefix / "include").string());

      for (const auto &def : plan.probe.defines)
        argv.push_back("-D" + def);

      for (const auto &compileOpt : plan.probe.compileOpts)
        argv.push_back(compileOpt);

      for (const auto &compilerArg : opt.compilerArgs)
        argv.push_back(compilerArg);

      argv.insert(argv.end(), compilationPolicy.linkOptions.begin(),
                  compilationPolicy.linkOptions.end());

      for (const auto &linkerArg : opt.linkerArgs)
        argv.push_back(linkerArg);

      for (const auto &dir : plan.probe.libDirs)
        argv.push_back("-L" + dir);

      for (const auto &lib : plan.probe.libs)
        argv.push_back("-l" + lib);

      for (const auto &linkOpt : plan.probe.linkOpts)
        argv.push_back(linkOpt);

      if (plan.probe.sdkUsage)
      {
        const auto &usage = *plan.probe.sdkUsage;
#if defined(__linux__)
        if (!usage.managedLibraries.empty())
          argv.push_back("-Wl,-rpath,$ORIGIN/.vix-runtime/" + usage.fingerprint);
#endif
        argv.push_back("-Wl,--start-group");
        bool needsThreads = false;
        std::vector<std::string> managed;
        for (const auto &[name, component] : usage.components)
        {
          (void)name;
          if (!component.library.empty())
            argv.push_back(component.library.string());
          needsThreads = needsThreads ||
              !component.systemRequirements.empty();
          for (const auto &required : component.managedRequirements)
            if (std::find(managed.begin(), managed.end(), required) == managed.end())
              managed.push_back(required);
        }
        argv.push_back("-Wl,--end-group");
        if (needsThreads) argv.push_back("-pthread");
        if (!managed.empty())
        {
          argv.push_back("-Wl,--push-state,--as-needed");
          for (const auto &required : managed)
            argv.push_back(usage.managedLibraries.at(required).string());
          argv.push_back("-Wl,--pop-state");
        }
      }

      return argv;
    }

    /**
     * @brief Build the runtime command for the direct path.
     */
    std::string make_direct_run_cmd(const Options &opt, const DirectScriptPlan &plan)
    {
      std::string cmd = process::quote(plan.binaryPath.string());
      cmd += join_quoted_args_local(opt.runArgs);
      return wrap_with_cwd_if_needed(opt, cmd);
    }

  } // namespace

  fs::path get_direct_scripts_cache_root(bool localCache)
  {
    if (localCache)
      return fs::current_path() / ".vix-scripts";

#ifdef _WIN32
    const char *home = vix::env::legacy::getenv("USERPROFILE");
#else
    const char *home = vix::env::legacy::getenv("HOME");
#endif

    if (home && *home)
      return fs::path(home) / ".vix" / "cache" / "scripts";

    return fs::path(".vix") / "cache" / "scripts";
  }

  std::string make_direct_script_cache_key(
      const fs::path &cppPath,
      const ScriptProbeResult &probe,
      const Options &opt)
  {
    const DirectBuildFingerprint fp =
        make_direct_build_fingerprint(cppPath, probe, opt);

    return direct_build_fingerprint_cache_key(fp);
  }

  DirectScriptCacheState load_direct_script_cache_state(
      const DirectScriptPlan &plan)
  {
    DirectScriptCacheState out{};

    out.rootDir = plan.cacheDir;
    out.binaryPath = plan.binaryPath;
    out.metaFile = plan.cacheDir / "meta.txt";
    out.failureMetaFile =
        plan.cacheDir / "failure.meta";

    out.stdoutLogPath =
        plan.cacheDir / "stdout.log";

    out.stderrLogPath =
        plan.cacheDir / "stderr.log";

    out.cacheKey = plan.cacheKey;

    out.rebuildReason.clear();
    out.cachedFailureExitCode = 0;
    out.cacheHit = false;
    out.cachedFailure = false;
    out.needsRebuild = true;

    /*
     * A previous compilation failure may keep its diagnostic payload,
     * but it must never suppress a future compilation attempt.
     *
     * Source files, generated headers, compiler state, or external
     * dependencies may have changed independently of the cached failure,
     * so failed builds are informational only and are not cache hits.
     */
    if (load_direct_failure_cache(
            plan,
            out))
    {
      out.cacheHit = false;
      out.cachedFailure = false;
      out.needsRebuild = true;
      out.cachedFailureExitCode = 0;
      out.rebuildReason =
          "previous compile failure";

      return out;
    }

    out.rebuildReason =
        direct_cache_rebuild_reason(
            plan,
            out);

    if (out.rebuildReason.empty())
    {
      out.cacheHit = true;
      out.needsRebuild = false;
    }

    return out;
  }

  DirectScriptPlan make_direct_script_plan(
      const Options &opt,
      const ScriptProbeResult &probe)
  {
    DirectScriptPlan plan{};
    plan.scriptPath = vix::engine::normalize_dependency_path(fs::absolute(opt.cppFile));
    plan.workingDir = plan.scriptPath.parent_path();

    const std::string stem = sanitize_exe_name(plan.scriptPath.stem().string());

    plan.exeName = stem.empty() ? "script" : stem;

    const auto fingerprintStart = std::chrono::steady_clock::now();
    plan.fingerprint = make_direct_build_fingerprint(plan.scriptPath, probe, opt);
    direct_perf_trace("fingerprint", fingerprintStart);
    plan.cacheKey = direct_build_fingerprint_cache_key(plan.fingerprint);
    plan.cacheDir = get_direct_scripts_cache_root(opt.localCache) / plan.cacheKey;

    static std::atomic<std::uint64_t> nextPending{0};
    const auto nonce =
        static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    const std::string pendingId = hex_u64(nonce) + "-" + hex_u64(nextPending.fetch_add(1));
    plan.pendingBinaryPath = plan.cacheDir / ("binary." + pendingId + ".pending");
    plan.pendingDependenciesPath = plan.cacheDir / ("dependencies." + pendingId + ".pending");

    plan.binaryPath = plan.cacheDir / (plan.exeName + executable_suffix());

    plan.shouldRun = true;
    plan.passthroughRuntime = !opt.forceServerLike;
    plan.effectiveTimeoutSec = effective_timeout_sec(opt);
    plan.probe = probe;
    plan.fingerprint.headerFingerprints =
        collect_direct_header_fingerprints(plan.scriptPath, plan.cacheDir / "dependencies.d");
    const auto dependencyHeaders = collect_header_fingerprints(probe);
    plan.fingerprint.headerFingerprints.insert(plan.fingerprint.headerFingerprints.end(),
                                               dependencyHeaders.begin(), dependencyHeaders.end());
    sort_unique(plan.fingerprint.headerFingerprints);

    plan.compileArgv = make_direct_compile_argv(opt, plan);
    vix::engine::process::Command displayCommand;
    displayCommand.argv = plan.compileArgv;
    plan.compileCmd = vix::engine::process::display_command(displayCommand);
    plan.runCmd = make_direct_run_cmd(opt, plan);

    const auto cacheValidationStart = std::chrono::steady_clock::now();
    plan.cacheState = load_direct_script_cache_state(plan);
    direct_perf_trace("cache_validation", cacheValidationStart);
    plan.shouldCompile = plan.cacheState.needsRebuild;
    print_direct_cache_trace(opt, plan, plan.cacheState);

    return plan;
  }

  bool persist_direct_script_cache_metadata(
      const DirectScriptPlan &plan)
  {
    if (!file_exists(plan.binaryPath))
      return false;

    /*
     * A successful compilation supersedes a previous negative cache.
     */
    std::error_code ec;

    fs::remove(
        plan.cacheDir / "failure.meta",
        ec);

    ec.clear();

    fs::remove(
        plan.cacheDir / "stdout.log",
        ec);

    ec.clear();

    fs::remove(
        plan.cacheDir / "stderr.log",
        ec);

    DirectScriptPlan completed = plan;
    completed.fingerprint.headerFingerprints =
        collect_direct_header_fingerprints(plan.scriptPath, plan.cacheDir / "dependencies.d");
    const auto dependencyHeaders = collect_header_fingerprints(plan.probe);
    completed.fingerprint.headerFingerprints.insert(completed.fingerprint.headerFingerprints.end(),
                                                    dependencyHeaders.begin(),
                                                    dependencyHeaders.end());
    sort_unique(completed.fingerprint.headerFingerprints);
    if (!header_fingerprints_available(completed.fingerprint.headerFingerprints))
      return false;
    const std::string meta = make_direct_cache_meta(plan.scriptPath, completed);

    return text::write_text_file(
        plan.cacheDir / "meta.txt",
        meta);
  }

  bool persist_direct_script_failure_cache(
      const DirectScriptPlan &plan,
      int exitCode,
      const std::string &stdoutText,
      const std::string &stderrText)
  {
    std::error_code ec;

    /*
     * Never leave an old successful artifact beside a failed state.
     */
    fs::remove(
        plan.binaryPath,
        ec);

    ec.clear();

    fs::remove(
        plan.cacheDir / "meta.txt",
        ec);

    ec.clear();

    /*
     * Write the diagnostic payload first and the marker last.
     *
     * This prevents an interrupted write from creating a valid-looking
     * negative cache without its diagnostic output.
     */
    if (!text::write_text_file(
            plan.cacheDir / "stdout.log",
            stdoutText))
    {
      return false;
    }

    if (!text::write_text_file(
            plan.cacheDir / "stderr.log",
            stderrText))
    {
      return false;
    }

    const std::string failureMeta =
        make_direct_failure_meta(
            plan,
            exitCode != 0 ? exitCode : 1);

    return text::write_text_file(
        plan.cacheDir / "failure.meta",
        failureMeta);
  }

  int report_cached_script_compile_failure(
      const DirectScriptPlan &plan,
      const DirectScriptCacheState &cache,
      bool verbose)
  {
    const std::string stdoutText =
        text::read_text_file_or_empty(
            cache.stdoutLogPath);

    const std::string stderrText =
        text::read_text_file_or_empty(
            cache.stderrLogPath);

    const std::string compileLog =
        stdoutText + stderrText;

    bool handled = false;

    if (!compileLog.empty())
    {
      handled =
          vix::cli::ErrorHandler::printBuildErrors(
              compileLog,
              plan.scriptPath,
              "Script compile failed",
              verbose);
    }

    if (!handled)
      error("Script compile failed.");

    return cache.cachedFailureExitCode != 0
               ? cache.cachedFailureExitCode
               : 1;
  }
  static int direct_tool_inputs_status(const DirectScriptPlan &plan)
  {
    if (plan.fingerprint.toolPreparationCancelled) return 130;
    if (!plan.fingerprint.toolInputs) return 1;
    vix::engine::InterruptionScope signals(true);
    if (!signals.valid()) return 2;
    vix::engine::process::ObservationOptions observation;
    observation.stopContext = &signals;
    observation.pollStop = [](void *context) noexcept { return static_cast<vix::engine::InterruptionScope *>(context)->signal() != 0; };
    std::string diagnostic;
    const auto valid = vix::engine::native::native_input_snapshot_matches(*plan.fingerprint.toolInputs, diagnostic, &observation);
    return signals.signal() ? 130 : valid ? 0 : 1;
  }

  int build_direct_script_artifact(const Options &opt, const DirectScriptPlan &plan,
                                   bool *compileStarted)
  {
    if (compileStarted) *compileStarted = false;
    std::error_code ec;
    const fs::path selectedCompiler{plan.fingerprint.compilerPath};
    if (!fs::is_regular_file(selectedCompiler, ec) || ec)
    {
      error("Selected C++ compiler is unavailable: " + selectedCompiler.string());
      return 2;
    }
    const std::string compilerName = selectedCompiler.filename().string();
    if (compilerName == "cl" || compilerName == "cl.exe" ||
        compilerName.starts_with("clang-cl"))
    {
      error("Selected C++ compiler does not support the GCC/Clang options used by direct builds: " +
            selectedCompiler.string());
      return 2;
    }
    const auto selectedPlatform = vix::engine::native::native_source_platform_from_compiler_target(plan.fingerprint.targetTriple);
    const auto hostPlatform = vix::engine::native::native_host_source_platform();
    if (selectedPlatform.operatingSystem && selectedPlatform.architecture &&
        (selectedPlatform.operatingSystem != hostPlatform.operatingSystem || selectedPlatform.architecture != hostPlatform.architecture))
    {
      error("Selected standalone compiler targets a different platform; use explicit --platform and --emit through the native Engine backend. Host SDK libraries cannot supply target dependencies.");
      return 2;
    }
    ec.clear();
    fs::create_directories(plan.cacheDir, ec);

    if (ec)
    {
      error("Failed to create direct script cache directory.");
      return 1;
    }

    if (const auto status = direct_tool_inputs_status(plan); status != 0)
    {
      error(status == 130 ? "Standalone toolchain validation cancelled." : "Standalone toolchain changed after planning; retry the build.");
      return status;
    }

    const DirectScriptCacheState &cache = plan.cacheState;

    if (cache.cachedFailure)
    {
      return report_cached_script_compile_failure(
          plan,
          cache,
          opt.verbose);
    }

    if (cache.needsRebuild)
    {
      const fs::path pendingBinary = plan.pendingBinaryPath;
      const fs::path pendingDependencies = plan.pendingDependenciesPath;
      std::error_code pendingError;
      fs::remove(pendingBinary, pendingError);
      pendingError.clear();
      fs::remove(pendingDependencies, pendingError);
      const auto compileStart = std::chrono::steady_clock::now();
      vix::engine::BuildTask task;
      task.id = "compile:" + plan.scriptPath.stem().string();
      task.kind = vix::engine::BuildTaskKind::Compile;
      task.command = plan.compileArgv;
      task.workingDirectory = plan.workingDir;
      vix::engine::Options engineOptions;
      engineOptions.projectDir = plan.workingDir;
      engineOptions.jobs = 1;
      engineOptions.forwardInterrupts = true;
      vix::cli::util::OperationProgress progress{"Compiling " + plan.scriptPath.stem().string(),
                                                std::cerr, opt.quiet, opt.verbose};
      progress.set_total(1);
      engineOptions.onEvent = [&](const vix::engine::Event &event)
      {
        progress.observe(event);
        if (event.kind == vix::engine::EventKind::TaskStarted)
        {
          if (compileStarted) *compileStarted = true;
          if (!opt.quiet && opt.verbose)
            vix::cli::style::info(std::cerr, "Compiling " + plan.scriptPath.stem().string());
        }
      };
      engineOptions.tasks.push_back(std::move(task));
      const auto executed = vix::engine::Engine{}.execute(engineOptions);
      progress.finish();
      LiveRunResult build;
      build.exitCode = executed.exitCode;
      if (!executed.taskResults.empty())
      {
        build.stdoutText = executed.taskResults.front().stdoutEvidence;
        build.stderrText = executed.taskResults.front().stderrEvidence;
      }
      direct_perf_trace("compiler_and_linker", compileStart);

      if (build.exitCode != 0)
      {
        pendingError.clear();
        fs::remove(pendingBinary, pendingError);
        pendingError.clear();
        fs::remove(pendingDependencies, pendingError);
        if (executed.status == vix::engine::ExecutionStatus::Cancelled)
          return 130;
        const auto toolStatus = direct_tool_inputs_status(plan);
        if (toolStatus == 130) return 130;
        if (toolStatus != 0)
          vix::cli::build::print_build_warning(std::cerr, "toolchain changed; the compilation failure will not be cached");
        else if (!persist_direct_script_failure_cache(
                plan,
                build.exitCode,
                build.stdoutText,
                build.stderrText))
        {
          vix::cli::build::print_build_warning(std::cerr, "unable to persist direct script failure cache");
        }

        bool handled = false;

        if (!build.stdoutText.empty() ||
            !build.stderrText.empty())
        {
          const std::string compileLog =
              build.stdoutText +
              build.stderrText;

          handled =
              vix::cli::ErrorHandler::printBuildErrors(
                  compileLog,
                  plan.scriptPath,
                  "Script compile failed",
                  opt.verbose);
        }

        if (!handled)
          error("Script compile failed.");

        return build.exitCode != 0
                   ? build.exitCode
                   : 1;
      }

      if (const auto status = direct_tool_inputs_status(plan); status != 0)
      {
        fs::remove(pendingBinary, pendingError); pendingError.clear(); fs::remove(pendingDependencies, pendingError);
        if (!build.stdoutText.empty()) std::cerr << build.stdoutText;
        if (!build.stderrText.empty()) std::cerr << build.stderrText;
        error(status == 130 ? "Standalone toolchain validation cancelled." : "Standalone toolchain changed during compilation; the artifact was not published.");
        return status;
      }

      const auto emittedDependencies = vix::engine::read_dependency_file(pendingDependencies);
      if (!fs::exists(pendingBinary) || !emittedDependencies ||
          !emittedDependencies->valid() ||
          !emittedDependencies->has_dependency(plan.scriptPath))
      {
        pendingError.clear();
        fs::remove(pendingBinary, pendingError);
        pendingError.clear();
        fs::remove(pendingDependencies, pendingError);
        error("Compiler did not produce an artifact with usable source dependencies.");
        return 1;
      }
      // Metadata commits the binary and depfile pair. Invalidate the old
      // marker before publishing either replacement.
      pendingError.clear();
      fs::remove(plan.cacheDir / "meta.txt", pendingError);
#ifdef _WIN32
      // std::filesystem::rename does not replace an existing destination on
      // Windows. The complete new binary already exists in the same directory.
      pendingError.clear();
      fs::remove(plan.binaryPath, pendingError);
      pendingError.clear();
      fs::remove(plan.cacheDir / "dependencies.d", pendingError);
#endif
      pendingError.clear();
      fs::rename(pendingBinary, plan.binaryPath, pendingError);
      if (pendingError)
      {
        error("Failed to publish compiled script artifact.");
        return 1;
      }
      pendingError.clear();
      fs::rename(pendingDependencies, plan.cacheDir / "dependencies.d", pendingError);
      if (pendingError)
      {
        error("Failed to publish compiler dependencies.");
        return 1;
      }

      const auto compilerText = build.stdoutText + build.stderrText;
      if (opt.verbose || !vix::cli::ErrorHandler::printCompilerWarnings(compilerText, false))
      {
        if (!build.stdoutText.empty()) std::cerr << build.stdoutText;
        if (!build.stderrText.empty()) std::cerr << build.stderrText;
      }

      const auto persistenceStart = std::chrono::steady_clock::now();
      if (!persist_direct_script_cache_metadata(plan))
        vix::cli::build::print_build_warning(std::cerr, "unable to persist direct script cache metadata");
      direct_perf_trace("cache_persistence", persistenceStart);
    }

    return 0;
  }

  vix::engine::native::NativeProject make_native_script_project(const fs::path &source,
      const ScriptProbeResult &probe)
  {
    namespace n = vix::engine::native;
    n::NativeProject project; project.format = 2; project.name = "standalone-source";
    n::NativeTarget target; target.name = "source";
    target.sources = {vix::cli::util::native_path_text(source.filename())};
    if (!probe.defines.empty()) target.definitions.push_back({n::UsageVisibility::private_, probe.defines});
    if (probe.sdkUsage)
    {
      if (probe.sdkUsage->nativeProject)
      {
        const auto name = sanitize_exe_name(vix::cli::util::native_path_text(source.stem()));
        target.outputName = name.empty() ? "script" : name;
        for (const auto &[component, dependency] : probe.sdkUsage->nativeProject->exports())
        { (void)dependency; target.sdkRequirements.push_back({n::UsageVisibility::private_, component}); }
      }
      else for (const auto &[component, descriptor] : probe.sdkUsage->components)
      { (void)descriptor; target.sdkRequirements.push_back({n::UsageVisibility::private_, component}); }
    }
    project.targets.push_back(std::move(target));
    return project;
  }

  int build_native_script_artifact(const Options &opt, const ScriptProbeResult &probe,
      fs::path &executable, std::vector<fs::path> *watchInputs, ScriptBuildObservation *observation)
  {
    namespace n = vix::engine::native;
    const auto source = vix::engine::normalize_dependency_path(fs::absolute(opt.cppFile));
    vix::engine::NativeBuildRequest request;
    request.projectRoot = source.parent_path(); request.target = "source";
    request.sourceProject = make_native_script_project(source, probe);
    request.usage = probe.sdkUsage;
    if (request.usage) request.configurationInputs = vix::cli::project::native::native_sdk_configuration_inputs(*request.usage);
    request.profile = opt.preset == "release" ? "release" : "debug";
    request.diagnosticMode = opt.diagnosticMode; request.jobs = 1;
    request.clean = opt.clean; request.forwardInterrupts = true;
    request.controls.retainInputSnapshots = watchInputs != nullptr;
    request.controls.compilerArguments = probe.compileOpts;
    for (const auto &include : probe.includeDirs)
      request.controls.compilerArguments.insert(request.controls.compilerArguments.end(), {"-I", include});
    request.controls.compilerArguments.insert(request.controls.compilerArguments.end(), opt.compilerArgs.begin(), opt.compilerArgs.end());
    request.controls.linkerArguments = opt.linkerArgs;
    request.stateDirectory = fs::absolute(get_direct_scripts_cache_root(opt.localCache) / "native" /
        vix::engine::sha256_hex(vix::cli::util::native_path_text(source)));
    vix::cli::util::OperationProgress progress{"Building " + vix::cli::util::native_path_text(source.stem()),
        std::cerr, opt.quiet, opt.verbose};
    request.onEvent = [&](const auto &event) { progress.observe(event); };
    const auto built = vix::engine::Engine{}.build(request);
    progress.finish();
    std::string output;
    for (const auto &task : built.execution.taskResults) output += task.stdoutEvidence + task.stderrEvidence;
    if (observation)
    {
      observation->direct = true; observation->sdkUsage = probe.sdkUsage;
      observation->nativeEnvironment = built.environment ?
          std::make_shared<const n::NativeToolchainEnvironment>(*built.environment) : nullptr;
      observation->compileStarted = std::any_of(built.execution.taskResults.begin(), built.execution.taskResults.end(),
          [&](const auto &result) {
            return result.started && std::any_of(built.plan.tasks.begin(), built.plan.tasks.end(),
                [&](const auto &task) { return task.id == result.taskId && task.kind == vix::engine::BuildTaskKind::Compile; });
          });
    }
    if (!built.success())
    {
      if (!output.empty() && !vix::cli::ErrorHandler::printCompilerOrLinkerErrors(output, opt.verbose, source.parent_path()))
        std::cerr << output;
      if (!built.diagnostic.empty()) error(built.diagnostic, vix::cli::diagnostics::Category::build);
      return built.execution.exitCode ? built.execution.exitCode : 1;
    }
    vix::cli::ErrorHandler::printCompilerWarnings(output, false);
    if (opt.verbose && !output.empty()) std::cerr << output;
    const auto artifact = std::find_if(built.plan.artifacts.begin(), built.plan.artifacts.end(),
        [](const auto &value) { return value.target == "source" && value.kind == n::TargetKind::executable && !value.imported; });
    if (artifact == built.plan.artifacts.end()) { error("Native source build did not publish its executable."); return 1; }
    executable = artifact->path;
    std::string issue;
    auto runtime = n::project_native_runtime_bundle(built.plan, executable, issue);
    if (!runtime) { error(issue, vix::cli::diagnostics::Category::build); return 1; }
    if (observation) observation->nativeRuntime = std::make_shared<const vix::engine::SdkRuntimeBundle>(std::move(*runtime));
    if (watchInputs)
    {
      std::set<fs::path> inputs{source};
      for (const auto &snapshot : built.verifiedInputSnapshots)
      {
        for (const auto &[path, identity] : snapshot.files) { (void)identity; inputs.insert(path); }
        for (const auto &input : snapshot.configurationInputs) inputs.insert(input.path);
      }
      watchInputs->assign(inputs.begin(), inputs.end());
    }
    return 0;
  }

  static int run_cpp_artifact(const Options &opt, const fs::path &script, const fs::path &binary,
      const std::optional<vix::cli::project::native::NativeSdkUsage> &usage,
      const std::string &command, bool passthrough, int timeout,
      std::shared_ptr<const vix::engine::native::NativeToolchainEnvironment> nativeEnvironment = {})
  {

    RuntimeLaunch launch;
    launch.nativeEnvironment = std::move(nativeEnvironment);
    launch.arguments.push_back(vix::cli::util::native_path_text(fs::absolute(binary)));
    launch.arguments.insert(launch.arguments.end(), opt.runArgs.begin(), opt.runArgs.end());
    launch.cwd = normalize_cwd_if_needed(opt.cwd);
    launch.verboseEvidence = opt.verbose;
    launch.diagnosticMode = opt.diagnosticMode;
    if (usage)
      for (const auto &[name, library] :
           usage->managedLibraries)
      {
        (void)name;
        const auto directory = library.parent_path().string();
        if (std::find(launch.runtimeLibraryDirs.begin(),
                      launch.runtimeLibraryDirs.end(), directory) ==
            launch.runtimeLibraryDirs.end())
          launch.runtimeLibraryDirs.push_back(directory);
      }
    const LiveRunResult run = run_cmd_live_filtered_capture(
        command,
        "Running script...",
        passthrough,
        timeout,
        want_any_sanitizer(opt.diagnosticMode),
        false, {}, {}, &launch);

    if (run.failureHandled) return run.exitCode;

    if (is_user_interrupt_result(run))
    {
      info(std::cerr, "Cancelled running program (SIGINT).");
      return 130;
    }

    bool handled = run.failureHandled;
    std::string runtimeLog = run.stderrText;
    runtimeLog += run.stdoutText;
    const vix::cli::errors::RuntimeCrashEvidence evidence{
        run.terminatedBySignal,
        run.termSignal};
    const bool hasRuntimeEvidence =
        vix::cli::errors::RawLogDetectors::hasAuthoritativeRuntimeEvidence(
            runtimeLog,
            evidence);

    if (run.exitCode == 0 && !hasRuntimeEvidence)
      emit_captured_program_output(run);

    if (!handled && run.exitCode != 0)
    {
      if (hasRuntimeEvidence)
      {
        handled = vix::cli::errors::RawLogDetectors::handleRuntimeCrash(
            runtimeLog,
            script,
            "run",
            evidence);
      }

      if (!handled && !runtimeLog.empty() && !run.printed_live)
        std::cerr << runtimeLog << "\n";
    }

    if (run.exitCode != 0 && !handled)
      std::cerr << "program exited with status " << run.exitCode << "\n";
    else
      handle_runtime_exit_code(run.exitCode, "run", handled, true);
    return run.exitCode;
  }

  int run_single_cpp_direct(const Options &opt, const DirectScriptPlan &plan)
  {
    const int buildCode = build_direct_script_artifact(opt, plan);
    if (buildCode != 0 || !plan.shouldRun) return buildCode;
    return run_cpp_artifact(opt, plan.scriptPath, plan.binaryPath, plan.probe.sdkUsage,
        plan.runCmd, plan.passthroughRuntime, plan.effectiveTimeoutSec);
  }

  int run_native_script(const Options &opt, const ScriptProbeResult &probe)
  {
    fs::path executable;
    ScriptBuildObservation observation;
    const auto result = build_native_script_artifact(opt, probe, executable, nullptr, &observation);
    if (result != 0) return result;
    const auto command = wrap_with_cwd_if_needed(opt,
        process::quote(vix::cli::util::native_path_text(executable)) + join_quoted_args_local(opt.runArgs));
    return run_cpp_artifact(opt, opt.cppFile, executable, probe.sdkUsage, command,
        !opt.forceServerLike, effective_timeout_sec(opt), std::move(observation.nativeEnvironment));
  }

} // namespace vix::commands::RunCommand::detail
