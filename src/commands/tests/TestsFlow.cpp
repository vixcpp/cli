/**
 * @file TestsFlow.cpp
 * Public argument parsing for the generic `vix test` command.
 */
#include <vix/cli/commands/tests/TestsDetail.hpp>
#include <vix/cli/project/ProjectDiscovery.hpp>
#include <vix/cli/util/NativePathText.hpp>

#include <filesystem>
#include <system_error>

namespace vix::commands::TestsCommand::detail
{
  namespace fs = std::filesystem;

  static fs::path normalize_project_dir(const fs::path &path)
  {
    std::error_code ec;
    const auto absolute = fs::absolute(path, ec);
    if (ec)
      return path;
    const auto canonical = fs::weakly_canonical(absolute, ec);
    return ec ? absolute : canonical;
  }

  Options parse(const std::vector<std::string> &args)
  {
    Options opt{};
    bool directorySelected = false;
    bool filterSelected = false;
    bool verboseSelected = false;
    bool quietSelected = false;
    std::optional<std::string> selectedPreset;
    std::optional<::vix::cli::commands::DiagnosticRequest> diagnosticRequest;
    for (std::size_t i = 0; i < args.size(); ++i)
    {
      const auto &arg = args[i];
      if (arg == "--ctest")
      {
        opt.ctestMode = true;
        if (i + 1 >= args.size())
        {
          opt.parseFailed = true;
          opt.parseError = "--ctest requires CTest arguments.";
          return opt;
        }
        for (++i; i < args.size(); ++i)
          opt.ctestArgs.push_back(args[i]);
        break;
      }
      std::string diagnosticError;
      if (vix::cli::commands::select_diagnostic_request_option(
              arg, diagnosticRequest, diagnosticError))
      {
        if (!diagnosticError.empty())
        {
          opt.parseFailed = true;
          opt.parseError = std::move(diagnosticError);
          return opt;
        }
        opt.diagnosticRequest = *diagnosticRequest;
        continue;
      }
      if (arg == "--backend" || arg.starts_with("--backend="))
      {
        std::string value;
        if (arg == "--backend")
        {
          if (i + 1 >= args.size() || args[i + 1].empty() || args[i + 1].front() == '-')
          { opt.parseFailed = true; opt.parseError = "Missing value for --backend."; return opt; }
          value = args[++i];
        }
        else value = arg.substr(10);
        if (!vix::cli::project::select_project_system(value, opt.projectSystem, opt.parseError))
        { opt.parseFailed = true; return opt; }
      }
      else if (arg == "-p" || arg.starts_with("-p=") || arg == "--platform" || arg.starts_with("--platform=") ||
               arg == "--sysroot" || arg.starts_with("--sysroot="))
      {
        const bool sdk = arg == "--sysroot" || arg.starts_with("--sysroot=");
        const auto equal = arg.find('=');
        std::string value;
        if (equal != std::string::npos) value = arg.substr(equal + 1);
        else if (i + 1 < args.size() && !args[i + 1].empty() && args[i + 1].front() != '-') value = args[++i];
        if (value.empty() || value.find('\0') != std::string::npos)
        { opt.parseFailed = true; opt.parseError = sdk ? "Missing value for --sysroot." : "Missing value for --platform."; return opt; }
        if (sdk)
        {
          auto path = normalize_project_dir(vix::cli::util::native_path_from_text(value));
          if (!opt.sysroot.empty() && opt.sysroot != path)
          { opt.parseFailed = true; opt.parseError = "Conflicting test sysroot selections."; return opt; }
          opt.sysroot = std::move(path);
        }
        else
        {
          if (value == "native") value.clear();
          if (opt.targetTriple && *opt.targetTriple != value)
          { opt.parseFailed = true; opt.parseError = "Conflicting test platform selections."; return opt; }
          opt.targetTriple = std::move(value);
        }
      }
      else if (arg == "--watch" || arg == "-w") opt.watch = true;
      else if (arg == "-r" || arg == "--release")
      {
        if (selectedPreset && *selectedPreset != "release")
        {
          opt.parseFailed = true;
          opt.parseError = "Conflicting test preset selections.";
          return opt;
        }
        selectedPreset = "release";
        opt.preset = "release";
      }
      else if (arg == "--preset" || arg.rfind("--preset=", 0) == 0)
      {
        std::string value;
        if (arg == "--preset")
        {
          if (i + 1 >= args.size() || args[i + 1].empty() || args[i + 1].front() == '-')
          {
            opt.parseFailed = true;
            opt.parseError = "Missing value for --preset.";
            return opt;
          }
          value = args[++i];
        }
        else value = arg.substr(9);
        if (value.empty() || (selectedPreset && *selectedPreset != value))
        {
          opt.parseFailed = true;
          opt.parseError = value.empty() ? "Missing value for --preset." :
            "Conflicting test preset selections.";
          return opt;
        }
        selectedPreset = value;
        opt.preset = std::move(value);
      }
      else if (arg == "--list") opt.list = true;
      else if (arg == "--fail-fast") opt.failFast = true;
      else if (arg == "--verbose") { opt.verbose = true; verboseSelected = true; }
      else if (arg == "--quiet" || arg == "-q") { opt.quiet = true; quietSelected = true; }
      else if (arg == "-d" || arg == "--dir")
      {
        if (i + 1 >= args.size() || args[i + 1].empty() || args[i + 1].front() == '-')
        {
          opt.parseFailed = true;
          opt.parseError = "Missing value for --dir.";
          return opt;
        }
        opt.projectDir = normalize_project_dir(args[++i]);
        directorySelected = true;
      }
      else if (arg.rfind("--dir=", 0) == 0)
      {
        if (arg.size() == 6)
        {
          opt.parseFailed = true;
          opt.parseError = "Missing value for --dir.";
          return opt;
        }
        opt.projectDir = normalize_project_dir(arg.substr(6));
        directorySelected = true;
      }
      else if (arg == "--")
      {
        opt.parseFailed = true;
        opt.parseError = "Raw test-runner arguments are not part of the public vix test interface.";
        return opt;
      }
      else if (!arg.empty() && arg.front() == '-')
      {
        opt.parseFailed = true;
        opt.parseError = "Unknown test option: " + arg;
        return opt;
      }
      else if (!filterSelected)
      {
        opt.testPattern = arg;
        filterSelected = true;
      }
      else
      {
        opt.parseFailed = true;
        opt.parseError = "vix test accepts one optional filter.";
        return opt;
      }
    }

    if (verboseSelected && quietSelected)
    {
      opt.parseFailed = true;
      opt.parseError = "--verbose and --quiet cannot be used together.";
      return opt;
    }
    if (opt.ctestMode && (filterSelected || opt.list || opt.watch || opt.failFast))
    {
      opt.parseFailed = true;
      opt.parseError = "--ctest cannot be combined with a filter, --list, --watch, or --fail-fast.";
      return opt;
    }
    if (opt.ctestMode &&
        (opt.targetTriple || !opt.sysroot.empty()))
    {
      opt.parseFailed = true;
      opt.parseError = "Native toolchain options cannot be combined with terminal --ctest mode.";
      return opt;
    }
    if (opt.ctestMode &&
        opt.diagnosticRequest.kind != ::vix::cli::commands::DiagnosticRequestKind::Unspecified)
    {
      opt.parseFailed = true;
      opt.parseError = "Diagnostic options cannot be combined with terminal --ctest mode.";
      return opt;
    }
    if (!directorySelected)
      opt.projectDir = normalize_project_dir(fs::current_path());
    if (opt.failFast && !opt.ctestMode)
    {
      opt.ctestArgs.push_back("--stop-on-failure");
      opt.ctestArgs.push_back("--parallel");
      opt.ctestArgs.push_back("1");
    }
    return opt;
  }
} // namespace vix::commands::TestsCommand::detail
