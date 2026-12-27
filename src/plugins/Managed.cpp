#include <vix/cli/plugins/Managed.hpp>
#include <vix/cli/ErrorHandler.hpp>
#include <vix/cli/diagnostics/IssueAdapters.hpp>
#include <vix/cli/distribution/Distribution.hpp>
#include <vix/cli/commands/Dispatch.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>
#include <vix/cli/project/native/GitPackageMetadataSource.hpp>
#include <vix/cli/project/native/PackageCommandRuntime.hpp>
#include <vix/cli/project/native/NativeDevelopmentRuntime.hpp>
#include <vix/cli/project/native/NativePackageInstall.hpp>
#include <vix/cli/project/native/PackageContentDigest.hpp>
#include <vix/cli/project/native/CanonicalHash.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/util/ProjectMutation.hpp>
#include <vix/cli/util/Ui.hpp>
#include <vix/cli/util/OperationProgress.hpp>
#include <vix/engine/Process.hpp>
#include <vix/engine/detail/tomlplusplus/toml.hpp>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace vix::cli::plugins
{
  namespace fs = std::filesystem;
  namespace n = project::native;
  namespace
  {
    struct PresentedFailure
    {
    };
    struct ArgumentFailure : std::runtime_error
    {
      using std::runtime_error::runtime_error;
    };
    void usage(bool condition, const char *message)
    {
      if (!condition)
        throw ArgumentFailure(message);
    }
    void require(bool condition, const char *message)
    {
      if (!condition)
        throw std::runtime_error(message);
    }
    int failure(const std::string &message,
                diagnostics::Category category = diagnostics::Category::package)
    {
      diagnostics::Diagnostic d;
      d.identity = category == diagnostics::Category::arguments ? "arguments.unrecognized"
                                                                : "package.unrecognized";
      d.origin = "Managed executable plugins";
      d.title = message;
      diagnostics::present_diagnostic(d, category, std::cerr);
      return 2;
    }
    bool name_valid(const std::string &s)
    {
      return !s.empty() && s.size() <= 48 && s.front() >= 'a' && s.front() <= 'z' &&
             std::all_of(s.begin(), s.end(), [](char c)
                         { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'; });
    }
    bool reserved(const std::string &s)
    {
      static const std::set<std::string> names{"plugin",      "help",  "version", "completion",
                                               "completions", "con",   "prn",     "aux",
                                               "nul",         "clock", "conin",   "conout"};
      return dispatch::global().has(s) || names.contains(s) ||
             (s.size() == 4 && (s.starts_with("com") || s.starts_with("lpt")) && s[3] >= '1' &&
              s[3] <= '9');
    }
    void safe_path(const fs::path &path)
    {
      fs::path prefix;
      for (const auto &part : fs::absolute(path))
      {
        require(part != "..", "Unsafe managed path");
        prefix /= part;
        std::error_code ec;
        const auto status = fs::symlink_status(prefix, ec);
        require(!fs::is_symlink(status), "Symbolic links are not allowed in managed plugin paths");
#ifdef _WIN32
        const auto attributes = GetFileAttributesW(prefix.c_str());
        require(attributes == INVALID_FILE_ATTRIBUTES ||
                    !(attributes & FILE_ATTRIBUTE_REPARSE_POINT),
                "Reparse points are not allowed in managed plugin paths");
#endif
        if (fs::is_regular_file(status))
          require(fs::hard_link_count(prefix) == 1, "Hard-linked managed files are not supported");
      }
    }
    const char *executable_name()
    {
#ifdef _WIN32
      return "executable.exe";
#else
      return "executable";
#endif
    }
    fs::path root(bool create = true)
    {
#ifdef _WIN32
      const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
      if (!create && size <= 1)
        return {};
      require(size > 1, "LOCALAPPDATA is required for managed plugins");
      std::wstring base(size, L'\0');
      const auto written = GetEnvironmentVariableW(L"LOCALAPPDATA", base.data(), size);
      require(written > 0 && written < size, "LOCALAPPDATA changed during discovery");
      base.resize(written);
      fs::path path = fs::path(base) / "vix" / "plugins";
#else
      const char *base = std::getenv("XDG_DATA_HOME");
      const char *home = std::getenv("HOME");
      if (!create && !(base && *base) && !(home && *home))
        return {};
      require((base && *base) || (home && *home),
              "A user data directory is required for managed plugins");
      fs::path path =
          (base && *base ? fs::path(base) : fs::path(home) / ".local/share") / "vix/plugins";
#endif
      require(path.is_absolute(), "Managed plugin data directory must be absolute");
      safe_path(path);
      if (!create)
        return path;
      fs::create_directories(path / "records");
      fs::create_directories(path / "generations");
      safe_path(path / "records");
      safe_path(path / "generations");
#ifndef _WIN32
      fs::permissions(path, fs::perms::owner_all, fs::perm_options::replace);
#endif
      return path;
    }
    std::string read(const fs::path &p, std::uintmax_t limit = 16 * 1024 * 1024)
    {
      safe_path(p);
      require(fs::is_regular_file(p) && fs::file_size(p) <= limit,
              "Missing or oversized plugin file");
      std::ifstream in(p, std::ios::binary);
      std::string bytes(static_cast<std::size_t>(fs::file_size(p)), '\0');
      in.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
      require(static_cast<std::size_t>(in.gcount()) == bytes.size() && in.peek() == EOF,
              "Plugin file changed or could not be read");
      return bytes;
    }
    std::string text(const toml::table &t, std::string_view key)
    {
      auto value = t[key].value<std::string>();
      require(value.has_value(), "Malformed plugin metadata or activation record");
      return *value;
    }
    std::string encode(const toml::table &t)
    {
      std::ostringstream out;
      out << t;
      return out.str();
    }
    bool generation_valid(const std::string &s)
    {
      return s.size() == 64 &&
             std::all_of(s.begin(), s.end(),
                         [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
    }
    // A lease is inherited by the executable and its ordinary descendants.
    // Cleanup uses an exclusive lease under the catalog lock, never process age.
    class Lease
    {
#ifdef _WIN32
      HANDLE handle_{INVALID_HANDLE_VALUE};
#else
      int fd_{-1};
#endif
    public:
      Lease(const fs::path &p, bool exclusive = false)
      {
        safe_path(p);
#ifdef _WIN32
        SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
        handle_ = CreateFileW(p.c_str(), GENERIC_READ | GENERIC_WRITE,
                              exclusive ? 0 : FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
#else
        fd_ = ::open(p.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW, 0600);
        if (fd_ >= 0 && ::flock(fd_, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0)
        {
          ::close(fd_);
          fd_ = -1;
        }
#endif
      }
      bool valid() const
      {
#ifdef _WIN32
        return handle_ != INVALID_HANDLE_VALUE;
#else
        return fd_ >= 0;
#endif
      }
      ~Lease()
      {
#ifdef _WIN32
        if (valid())
          CloseHandle(handle_);
#else
        if (valid())
          ::close(fd_);
#endif
      }
      Lease(const Lease &) = delete;
    };
    void sync_artifact(const fs::path &path)
    {
#ifdef _WIN32
      HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      require(handle != INVALID_HANDLE_VALUE, "Could not open artifact for durable publication");
      const bool ok = FlushFileBuffers(handle) != 0;
      CloseHandle(handle);
      require(ok, "Could not flush executable artifact");
#else
      const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
      require(fd >= 0, "Could not open artifact for durable publication");
      const bool ok = ::fsync(fd) == 0;
      ::close(fd);
      require(ok, "Could not flush executable artifact");
      const int directory = ::open(path.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
      require(directory >= 0, "Could not open generation directory");
      const bool directoryOk = ::fsync(directory) == 0;
      ::close(directory);
      require(directoryOk, "Could not flush generation directory");
#endif
    }
    using Records = std::map<std::string, std::string>;
    Records records(const fs::path &r)
    {
      Records result;
      for (const auto &entry : fs::directory_iterator(r / "records"))
      {
        require(entry.path().extension() == ".toml" && name_valid(entry.path().stem().string()),
                "Invalid managed catalog entry");
        result.emplace(entry.path().stem().string(), read(entry.path()));
      }
      return result;
    }
    void collect(const fs::path &r)
    {
      const auto active = records(r);
      std::set<std::string> live;
      for (const auto &[name, bytes] : active)
      {
        (void)name;
        const auto record = toml::parse(bytes);
        const auto id = text(record, "generation");
        require(generation_valid(id), "Invalid managed generation identity");
        live.insert(id);
      }
      for (const auto &entry : fs::directory_iterator(r / "generations"))
      {
        const auto id = entry.path().filename().string();
        require(generation_valid(id), "Invalid managed generation directory");
        safe_path(entry.path());
        if (live.contains(id))
          continue;
        bool removable = false;
        {
          Lease lease(entry.path() / ".lease", true);
          removable = lease.valid();
        }
        if (removable)
          fs::remove_all(entry.path());
      }
    }
    toml::table record(const std::string &name, const std::string &bytes)
    {
      auto r = toml::parse(bytes);
      require(r["format"].value<int>() == 1 && text(r, "name") == name &&
                  generation_valid(text(r, "generation")),
              "Invalid plugin activation record");
      const auto commit = text(r, "commit");
      require((commit.size() == 40 || commit.size() == 64) &&
                  std::all_of(commit.begin(), commit.end(), [](char c)
                              { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }),
              "Invalid installed commit identity");
      const auto digest = text(r, "executable_digest");
      require(digest.starts_with("sha256:") && generation_valid(digest.substr(7)),
              "Invalid installed executable digest");
      return r;
    }
    void publish(const fs::path &r, const std::string &name, const Records &snapshot,
                 const std::optional<std::string> &bytes)
    {
      util::ProjectMutationLock lock(r);
      require(lock.acquired(), "Plugin catalog is busy or recovery failed");
      const auto current = records(r);
      auto before = snapshot.find(name), now = current.find(name);
      require(
          (before == snapshot.end() && now == current.end()) ||
              (before != snapshot.end() && now != current.end() && before->second == now->second),
          "Plugin activation changed concurrently; retry the operation");
      util::ProjectMutationTransaction transaction(r);
      std::string error;
      const auto path = r / "records" / (name + ".toml");
      require(bytes ? transaction.stage_write(path, *bytes, error)
                    : transaction.stage_delete(path, error),
              "Could not stage plugin activation");
      require(transaction.commit(error), "Could not publish plugin activation");
      try
      {
        collect(r);
      }
      catch (const std::exception &)
      {
        diagnostics::Diagnostic warning;
        warning.severity = diagnostics::Severity::warning;
        warning.identity = "package.unrecognized";
        warning.title =
            "Plugin activation changed successfully; obsolete storage cleanup is deferred";
        warning.helps = {"Retry vix plugin list after resolving local filesystem access failures"};
        diagnostics::present_diagnostic(warning, diagnostics::Category::package, std::cerr);
      }
    }
    void check_native_closure(const fs::path &source)
    {
      auto parsed = n::parse_native_manifest_file(source / "vix.toml");
      usage(parsed.valid(), "Plugin requires a valid native vix.toml");
      for (const auto &target : parsed.value->targets)
        require(target.kind != n::TargetKind::shared_library,
                "Managed shared-library runtime deployment is not supported for plugins");
      if (fs::exists(source / "vix.package.toml"))
      {
        auto contract = n::parse_package_contract_file(source / "vix.package.toml");
        require(contract.valid() &&
                    std::holds_alternative<n::NativeVixIntegration>(contract.value->integration),
                "Plugins require native package integrations with statically supported runtime "
                "closure");
      }
    }
    toml::array verify_runtime_closure(const fs::path &generation, const fs::path &executable)
    {
      // Our own inspection script reads executable metadata; it never loads or
      // executes the plugin. CMake selects the native objdump/otool/dumpbin tool.
      const auto script = generation / "inspect-runtime.cmake";
      const auto output = generation / "runtime-libraries.txt";
      {
        std::ofstream out(script);
        out << R"cmake(file(GET_RUNTIME_DEPENDENCIES
  EXECUTABLES "${PLUGIN_EXECUTABLE}"
  RESOLVED_DEPENDENCIES_VAR resolved
  UNRESOLVED_DEPENDENCIES_VAR unresolved
  CONFLICTING_DEPENDENCIES_PREFIX conflict)
if(unresolved OR conflict_FILENAMES)
  message(FATAL_ERROR "Unsupported unresolved or conflicting executable runtime closure")
endif()
file(WRITE "${PLUGIN_CLOSURE}" "")
foreach(library IN LISTS resolved)
  file(APPEND "${PLUGIN_CLOSURE}" "${library}\n")
endforeach()
)cmake";
        out.close();
        require(bool(out), "Could not prepare runtime metadata inspection");
      }
      const auto utf8 = [](const fs::path &path)
      {
        const auto value = path.u8string();
        return std::string(value.begin(), value.end());
      };
      engine::process::Command command;
      command.argv = {"cmake", "-DPLUGIN_EXECUTABLE:FILEPATH=" + utf8(executable),
                      "-DPLUGIN_CLOSURE:FILEPATH=" + utf8(output), "-P", utf8(script)};
      command.mergeStdErr = false;
      engine::process::ObservationOptions options;
      options.standardInput = std::string_view{};
      options.ownProcessGroup = true;
      options.forwardInterrupts = true;
      options.retainedBytes = 1024 * 1024;
      auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(5);
      options.stopContext = &deadline;
      options.pollStop = [](void *context) noexcept
      {
        return std::chrono::steady_clock::now() >=
               *static_cast<std::chrono::steady_clock::time_point *>(context);
      };
      const auto observed = engine::process::observe(command, options);
      require(
          observed.started && observed.exitCode == 0 && observed.captureComplete &&
              observed.evidenceComplete && !observed.interrupted,
          "Executable runtime closure could not be verified by the native CMake inspection tools");
      std::istringstream libraries(read(output, 1024 * 1024));
      toml::array result;
      std::vector<fs::path> allowed;
#ifdef _WIN32
      wchar_t system[MAX_PATH + 1]{};
      const auto length = GetSystemDirectoryW(system, MAX_PATH + 1);
      require(length && length <= MAX_PATH, "Windows system runtime directory unavailable");
      allowed.emplace_back(system);
#elif defined(__APPLE__)
      allowed = {"/usr/lib", "/System/Library"};
#else
      allowed = {"/lib", "/lib64", "/usr/lib", "/usr/lib64"};
#endif
      std::string line;
      while (std::getline(libraries, line))
      {
        if (line.empty())
          continue;
        if (line.back() == '\r')
          line.pop_back();
        const auto path = fs::canonical(fs::path(std::u8string(line.begin(), line.end())));
        bool supported = false;
        for (const auto &base : allowed)
        {
          if (!fs::exists(base))
            continue;
          const auto relative = path.lexically_relative(fs::canonical(base));
          if (!relative.empty() && !relative.is_absolute() &&
              std::none_of(relative.begin(), relative.end(),
                           [](const auto &part) { return part == ".."; }))
            supported = true;
        }
        require(supported, "Executable requires a non-system shared library; managed runtime "
                           "deployment is unsupported");
        result.push_back(utf8(path));
      }
      fs::remove(script);
      fs::remove(output);
      return result;
    }
    void install(const std::vector<std::string> &arguments, const fs::path &r,
                 const Records &snapshot, const std::optional<std::string> &updating)
    {
      auto parsed = n::parse_native_add_arguments(arguments);
      usage(parsed.valid(), "Expected a credential-free Git URL and one optional branch, tag or "
                            "full commit selector");
      require(distribution::detect_host_platform().valid(),
              "Managed plugins are unsupported on this host platform");
      n::GitPackageIdentity identity;
      n::GitRevisionRequirement revision;
      n::NativeGitCommandRunner runner;
      n::GitPackageMetadataSource git(r / "acquisition", runner);
      if (parsed.value->implicitDefaultBranch)
      {
        identity = *parsed.value->implicitDefaultBranch;
        auto branch = git.discover_default_branch(identity);
        require(branch.valid(), "Could not discover the Git default branch");
        revision = n::BranchRevision{*branch.branch};
      }
      else
      {
        require(parsed.value->requirement &&
                    std::holds_alternative<n::GitRequirement>(parsed.value->requirement->source),
                "Plugin installation requires a Git repository");
        const auto &requirement = std::get<n::GitRequirement>(parsed.value->requirement->source);
        identity = {requirement.normalizedRepository, true};
        revision = requirement.revision;
      }
      util::OperationProgress fetchProgress{"Fetching plugin"};
      auto acquired = git.acquire_source_tree(identity, revision);
      fetchProgress.finish();
      if (acquired.status != n::GitQueryStatus::found || !acquired.tree)
        throw std::runtime_error("Could not acquire immutable Git source: " + acquired.diagnostic);
      for (const auto &entry : acquired.tree->entries)
        require(entry.kind == n::CanonicalPackageEntryKind::file,
                "Plugin source symbolic links are unsupported");
      auto canonical = n::canonicalize_package_content_tree(*acquired.tree);
      require(canonical.valid(), "Git source cannot be represented as verified canonical content");
      n::FilesystemPackageContentStore store(n::package_content_store_path());
      n::CanonicalPackageContentVerifier verifier;
      auto verified = verifier.verify(
          std::make_shared<n::CanonicalPackageContentCandidate>(std::move(*acquired.tree)),
          *canonical.contentId);
      require(verified.valid() && store.admit(*verified.value).valid(),
              "Could not admit verified plugin source content");
      std::string id;
      fs::path generation;
      std::unique_ptr<Lease> lease;
      {
        util::ProjectMutationLock lock(r);
        require(lock.acquired(), "Plugin catalog is busy");
        collect(r);
        do
        {
          id = n::sha256_hex(
              identity.normalizedRepository +
              std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
          generation = r / "generations" / id;
        } while (!fs::create_directory(generation));
        lease = std::make_unique<Lease>(generation / ".lease");
        require(lease->valid(), "Could not own plugin build generation");
      }
      try
      {
        const auto materialized =
            n::materialize_package_content(*canonical.contentId, store, generation / "source");
        require(materialized.valid(), "Could not materialize verified plugin source");
        const auto source = *materialized.path;
        const auto metadata = toml::parse(read(source / "vix.plugin.toml", 16384));
        require(metadata.size() == 3 && metadata["format"].value<int>() == 1,
                "Invalid vix.plugin.toml schema");
        const auto name = text(metadata, "name"), target = text(metadata, "target");
        require(name_valid(name) && !reserved(name), "Invalid or reserved plugin name");
        require(!updating || *updating == name,
                "An update cannot change the installed plugin name");
        if (auto old = snapshot.find(name); old != snapshot.end())
          require(text(record(name, old->second), "repository") == identity.normalizedRepository,
                  "A different repository already owns this plugin name");
        check_native_closure(source);
        const auto project = n::parse_native_manifest_file(source / "vix.toml");
        auto selected = std::find_if(project.value->targets.begin(), project.value->targets.end(),
                                     [&](const auto &t) { return t.name == target; });
        require(selected != project.value->targets.end() &&
                    selected->kind == n::TargetKind::executable,
                "Plugin target must explicitly name a native executable");
        // Resolve once; Install and Build consume this exact lock, never Update again.
        if (n::run_native_update_command({}, source) != 0)
          throw PresentedFailure{};
        const auto lockBytes =
            fs::exists(source / "vix.lock") ? read(source / "vix.lock") : std::string{};
        if (n::run_native_install_command({}, source) != 0)
          throw PresentedFailure{};
        const auto packages = n::package_materialization_root(source);
        if (fs::exists(packages))
          for (const auto &entry : fs::recursive_directory_iterator(packages))
            if (entry.path().filename() == "vix.package.toml")
              check_native_closure(entry.path().parent_path());
        n::NativeDevelopmentHooks hooks;
        hooks.forwardInterrupts = true;
        util::OperationProgress buildProgress{"Building plugin"};
        hooks.planReady = [&](std::size_t total) { buildProgress.set_total(total); };
        hooks.transferBytes = [&](std::size_t count) { buildProgress.transferred(count); };
        hooks.engineEvent = [&](const vix::engine::Event &event) { buildProgress.observe(event); };
        const auto built = n::build_native_runnable_project(source, target, "release",
                                                            n::AcquisitionMode::offline, &hooks);
        buildProgress.finish();
        if (!built.success())
        {
          if (!ErrorHandler::printCompilerOrLinkerErrors(built.output + built.stderrOutput, false))
            diagnostics::present_diagnostic(
                diagnostics::from_native_failure(built, "Plugin build failed"),
                diagnostics::Category::build, std::cerr);
          throw PresentedFailure{};
        }
        require(built.artifactPath.has_value(),
                "Plugin build did not identify its executable artifact");
        require((fs::exists(source / "vix.lock") ? read(source / "vix.lock") : std::string{}) ==
                    lockBytes,
                "Plugin dependency lock changed during build");
        safe_path(*built.artifactPath);
        const auto executable = generation / executable_name();
        fs::copy_file(*built.artifactPath, executable);
        fs::permissions(executable, fs::status(*built.artifactPath).permissions());
        const auto digest = n::sha256_digest(read(executable, 256 * 1024 * 1024));
        sync_artifact(executable);
        const auto runtimeLibraries = verify_runtime_closure(generation, executable);
        toml::table receipt{{"format", 1},
                            {"name", name},
                            {"repository", identity.normalizedRepository},
                            {"commit", acquired.commit},
                            {"source_digest", canonical.contentId->digest()},
                            {"dependency_lock", lockBytes},
                            {"target", target},
                            {"generation", id},
                            {"executable_digest", digest},
                            {"profile", "release"}};
        std::visit(
            [&](const auto &ref)
            {
              using T = std::decay_t<decltype(ref)>;
              receipt.insert("selector", std::is_same_v<T, n::BranchRevision> ? "--branch"
                                         : std::is_same_v<T, n::TagRevision>  ? "--tag"
                                                                              : "--commit");
              receipt.insert("reference", ref.value);
            },
            revision);
        require(!built.buildConfiguration.empty(), "Build toolchain evidence is unavailable");
        receipt.insert("build_configuration", built.buildConfiguration);
        receipt.insert("system_runtime_libraries", runtimeLibraries);
        ErrorHandler::printCompilerWarnings(built.output + built.stderrOutput, false);
        const auto host = distribution::detect_host_platform();
        require(host.valid(), "Managed plugins are unsupported on this host platform");
        receipt.insert("host", host.value->canonical());
        // The supported deployment consists solely of this executable and host
        // runtimes. Build trees are not runtime resources or activation state.
        fs::remove_all(generation / "source");
        publish(r, name, snapshot, encode(receipt));
        if (!util::quiet_progress)
          style::message(std::cerr, style::MessageKind::success,
            "Installed " + name + " at " + acquired.commit);
      }
      catch (...)
      {
        lease.reset();
        try
        {
          util::ProjectMutationLock lock(r);
          if (lock.acquired())
            collect(r);
        }
        catch (...)
        {
          // Preserve the installation failure. A later management operation
          // retries collection of unreferenced, unlocked generations.
        }
        throw;
      }
    }
  } // namespace
  int help()
  {
    std::cout << "Usage:\n  vix plugin install <git-url> [--branch <name> | --tag <name> | "
                 "--commit <full-id>]\n"
                 "  vix plugin update <name>\n  vix plugin remove <name>\n  vix plugin list\n\n"
                 "Install explicitly selected native executables from trusted source. Builds "
                 "execute as your user.\n";
    return 0;
  }
  int manage(const std::vector<std::string> &args)
  {
    try
    {
      if (args.size() == 1 && (args[0] == "--help" || args[0] == "-h"))
        return help();
      usage(!args.empty(), "Expected plugin install, update, remove or list");
      const auto r = root();
      Records snapshot;
      {
        util::ProjectMutationLock lock(r);
        require(lock.acquired(), "Plugin catalog is busy or recovery failed");
        collect(r);
        snapshot = records(r);
      }
      if (args[0] == "list")
      {
        usage(args.size() == 1, "plugin list accepts no operands");
        for (const auto &[name, bytes] : snapshot)
          std::cout << name << ' ' << text(record(name, bytes), "commit") << '\n';
      }
      else if (args[0] == "install")
        install({args.begin() + 1, args.end()}, r, snapshot, std::nullopt);
      else
      {
        usage(args.size() == 2 && name_valid(args[1]), "Expected one installed plugin name");
        auto found = snapshot.find(args[1]);
        require(found != snapshot.end(), "Plugin is not installed");
        if (args[0] == "remove")
          publish(r, args[1], snapshot, std::nullopt);
        else if (args[0] == "update")
        {
          auto old = record(args[1], found->second);
          install({text(old, "repository"), text(old, "selector"), text(old, "reference")}, r,
                  snapshot, args[1]);
        }
        else
          throw ArgumentFailure("Unknown plugin management operation");
      }
      return 0;
    }
    catch (const toml::parse_error &)
    {
      return failure("Malformed plugin metadata or activation record");
    }
    catch (const ArgumentFailure &e)
    {
      return failure(e.what(), diagnostics::Category::arguments);
    }
    catch (const PresentedFailure &)
    {
      return 2;
    }
    catch (const std::exception &e)
    {
      return failure(e.what());
    }
  }
  std::optional<int> installed_help(const std::string &name)
  {
    if (!name_valid(name) || reserved(name))
      return std::nullopt;
    try
    {
      const auto r = root(false);
      if (!fs::exists(r))
        return std::nullopt;
      util::ProjectMutationLock lock(r);
      require(lock.acquired(), "Plugin catalog is busy or recovery failed");
      const auto path = r / "records" / (name + ".toml");
      if (!fs::exists(fs::symlink_status(path)))
        return std::nullopt;
      auto entry = record(name, read(path));
      std::cout << "Installed plugin: " << name << "\nRevision: " << text(entry, "commit")
                << "\nUsage: vix " << name
                << " <arguments...>\nAll following arguments belong to the plugin.\n";
      return 0;
    }
    catch (const toml::parse_error &)
    {
      return failure("Malformed plugin metadata or activation record");
    }
    catch (const ArgumentFailure &e)
    {
      return failure(e.what(), diagnostics::Category::arguments);
    }
    catch (const PresentedFailure &)
    {
      return 2;
    }
    catch (const std::exception &e)
    {
      return failure(e.what());
    }
  }
  std::optional<int> dispatch(const std::string &name, const std::vector<std::string> &arguments)
  {
    if (!name_valid(name) || reserved(name))
      return std::nullopt;
    try
    {
      const auto r = root(false);
      if (!fs::exists(r))
        return std::nullopt;
      fs::path executable;
      std::unique_ptr<Lease> lease;
      {
        util::ProjectMutationLock lock(r);
        require(lock.acquired(), "Plugin catalog is busy or recovery failed");
        const auto path = r / "records" / (name + ".toml");
        if (!fs::exists(fs::symlink_status(path)))
          return std::nullopt;
        auto entry = record(name, read(path));
        const auto host = distribution::detect_host_platform();
        require(host.valid() && text(entry, "host") == host.value->canonical(),
                "Installed plugin host platform does not match this Vix host");
        const auto generation = r / "generations" / text(entry, "generation");
        lease = std::make_unique<Lease>(generation / ".lease");
        require(lease->valid(), "Plugin generation is unavailable");
        executable = generation / executable_name();
        require(n::sha256_digest(read(executable, 256 * 1024 * 1024)) ==
                    text(entry, "executable_digest"),
                "Installed plugin executable digest mismatch");
      }
      engine::process::Command command;
      const auto utf8Path = executable.u8string();
      command.argv = {std::string(utf8Path.begin(), utf8Path.end())};
      command.argv.insert(command.argv.end(), arguments.begin(), arguments.end());
      command.mergeStdErr = false;
      engine::process::ObservationOptions options;
      options.inheritOutput = true;
      options.forwardInterrupts = true;
      auto result = engine::process::observe(command, options);
      require(result.started && result.errorMessage.empty(), "Could not execute installed plugin");
      lease.reset();
      try
      {
        util::ProjectMutationLock lock(r);
        if (lock.acquired())
          collect(r);
      }
      catch (const std::exception &)
      {
        // Storage maintenance must never replace the application's exit status.
        // The next management operation retries generation retirement.
      }
      return result.exitCode;
    }
    catch (const toml::parse_error &)
    {
      return failure("Malformed plugin metadata or activation record");
    }
    catch (const ArgumentFailure &e)
    {
      return failure(e.what(), diagnostics::Category::arguments);
    }
    catch (const PresentedFailure &)
    {
      return 2;
    }
    catch (const std::exception &e)
    {
      return failure(e.what());
    }
  }
} // namespace vix::cli::plugins
