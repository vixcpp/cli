#include <vix/cli/diagnostics/SanitizerEvidence.hpp>
#include <vix/engine/Process.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
namespace d = vix::cli::diagnostics;
namespace p = vix::engine::process;

static void require(bool value, const char *message)
{ if (!value) throw std::runtime_error(message); }

#ifndef _WIN32
static void report_file(const fs::path &path, const std::string &text)
{
  std::ofstream out(path,std::ios::binary);
  out << text;
  out.close();
  fs::permissions(path,fs::perms::owner_read|fs::perms::owner_write,
                  fs::perm_options::replace);
}
#endif

int main(int argc, char **argv)
{
  if (argc == 2 && std::string(argv[1]) == "--fake")
  {
    std::cout << "fake.cpp:2:3: runtime error: signed integer overflow\n";
    std::cerr << "fake.cpp:4:5: runtime error: signed integer overflow\n";
    return 7;
  }
  try
  {
    const fs::path parent = argc >= 2 ? fs::path(argv[1]) : fs::current_path();
#ifdef _WIN32
    d::SanitizerReportDestination unavailable(parent);
    require(!unavailable.available(), "Windows report ACL path must stay unavailable");
    require(unavailable.inspect(1,d::SanitizerKind::undefined).status==d::ReportStatus::unsupported,
            "unsupported platform misclassified");
#else
    d::SanitizerReportDestination invalidParent(parent / "nonexistent-report-parent");
    require(!invalidParent.available() && !invalidParent.error().empty(),
            "invalid report destination silently accepted");
    fs::path firstDirectory;
    {
      d::SanitizerReportDestination destination(parent);
      require(destination.available(), "private report directory unavailable");
      firstDirectory=destination.log_prefix().parent_path();
      require(destination.inspect(123,d::SanitizerKind::undefined).status==d::ReportStatus::missing,
              "missing report classification");
      report_file(destination.log_prefix().string()+".123",
                  "one.cpp:1:2: runtime error: first\n"
                  "one.cpp:2:3: runtime error: second\n");
      const auto good=destination.inspect(123,d::SanitizerKind::undefined);
      require(good.status==d::ReportStatus::corroborated && good.findings.size()==2 &&
              good.complete, "recovering report findings");
      report_file(firstDirectory / "ubsan.123",
                  "one.cpp:3:4: runtime error: division by zero\n");
      const auto callback=destination.inspect(123,d::SanitizerKind::undefined,
          1024,64,"ubsan");
      require(callback.status==d::ReportStatus::corroborated &&
              callback.findings.size()==1,
              "runtime callback report was not validated independently");
      const auto capped=destination.inspect(123,d::SanitizerKind::undefined,1024,1);
      require(capped.status==d::ReportStatus::corroborated && capped.findings.size()==1 &&
              !capped.complete, "finding cap completeness");
      report_file(destination.log_prefix().string()+".999", "runtime error: unrelated\n");
      require(destination.inspect(123,d::SanitizerKind::undefined).status==d::ReportStatus::mismatched,
              "mismatched PID accepted");
    }
    require(!fs::exists(firstDirectory), "report evidence survived owner destruction");
    {
      d::SanitizerReportDestination destination(parent);
      require(destination.available(), "second destination unavailable");
      const fs::path file=destination.log_prefix().string()+".123";
      report_file(file,"fake report text\n");
      require(destination.inspect(123,d::SanitizerKind::undefined).status==d::ReportStatus::malformed,
              "malformed artifact accepted");
      report_file(file,"ERROR: LeakSanitizer: detected memory leaks\n");
      require(destination.inspect(123,d::SanitizerKind::address).status==
              d::ReportStatus::corroborated,
              "owned LeakSanitizer report was not recognized");
      fs::last_write_time(file,fs::file_time_type::clock::now()-std::chrono::hours(1));
      require(destination.inspect(123,d::SanitizerKind::undefined).status==d::ReportStatus::stale,
              "stale artifact accepted");
    }
    {
      d::SanitizerReportDestination destination(parent);
      require(destination.available(), "third destination unavailable");
      const fs::path file=destination.log_prefix().string()+".123";
      std::ofstream out(file,std::ios::binary);
      out.seekp(16*1024*1024); out.put('x'); out.close();
      fs::permissions(file,fs::perms::owner_read|fs::perms::owner_write,
                      fs::perm_options::replace);
      require(destination.inspect(123,d::SanitizerKind::undefined).status==d::ReportStatus::oversized,
              "oversized artifact accepted");
    }
    {
      d::SanitizerReportDestination destination(parent);
      require(destination.available(), "fourth destination unavailable");
      const fs::path file=destination.log_prefix().string()+".123";
      fs::create_symlink("/etc/passwd",file);
      require(destination.inspect(123,d::SanitizerKind::undefined).status==d::ReportStatus::unsafe_artifact,
              "symlink artifact accepted");
    }
    {
      d::SanitizerReportDestination destination(parent);
      require(destination.available(), "fake-report destination unavailable");
      p::Command fake;
      fake.argv={fs::absolute(argv[0]).string(),"--fake"};
      fake.mergeStdErr=false;
      fake.environment.push_back({"UBSAN_OPTIONS",
        "log_path="+destination.log_prefix().string()});
      const auto observed=p::observe(fake);
      require(observed.exitCode==7 &&
              observed.stdoutEvidence.find("runtime error:")!=std::string::npos &&
              observed.stderrEvidence.find("runtime error:")!=std::string::npos &&
              destination.inspect(observed.processId,d::SanitizerKind::undefined).status==
                d::ReportStatus::missing,
              "fake child text became a sanitizer-owned report");
    }
    if (argc >= 3)
    {
      d::SanitizerReportDestination destination(parent);
      require(destination.available(), "runtime destination unavailable");
      const std::string requested = argc >= 4 ? argv[3] : "ubsan";
      const auto kind = requested == "asan" ? d::SanitizerKind::address :
        requested == "tsan" || requested == "tsan_fail" ? d::SanitizerKind::thread :
        d::SanitizerKind::undefined;
      const std::string optionName = kind == d::SanitizerKind::address ? "ASAN_OPTIONS" :
        kind == d::SanitizerKind::thread ? "TSAN_OPTIONS" : "UBSAN_OPTIONS";
      p::Command command;
      command.argv={argv[2]};
      command.mergeStdErr=false;
      command.environment.push_back({optionName,
        "log_path="+destination.log_prefix().string()+
        (kind == d::SanitizerKind::address ? ":abort_on_error=1:detect_leaks=1" :
         kind == d::SanitizerKind::thread ? ":halt_on_error=1" :
                                             ":halt_on_error=0:print_stacktrace=1")});
      const auto observed=p::observe(command);
      require(observed.started && observed.processId!=0 && observed.captureComplete,
              "runtime process observation");
      const auto report=destination.inspect(observed.processId,kind);
      if (requested == "tsan_fail")
        require(observed.exitCode!=0 && report.status==d::ReportStatus::missing,
                "runtime initialization failure became a sanitizer finding");
      else
      {
        const int expectedExit = kind == d::SanitizerKind::undefined ? 0 :
          kind == d::SanitizerKind::thread ? 66 : 134;
        const std::size_t expectedFindings = kind == d::SanitizerKind::undefined ? 2 : 1;
        require(observed.exitCode==expectedExit &&
                report.status==d::ReportStatus::corroborated &&
                report.findings.size()==expectedFindings,
                "actual runtime report discovery");
      }
    }
#endif
  }
  catch (const std::exception &ex)
  {
    std::cerr << "SanitizerEvidenceTests: " << ex.what() << '\n';
    return 1;
  }
}
