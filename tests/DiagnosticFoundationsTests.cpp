#include <vix/cli/diagnostics/Catalog.hpp>
#include <vix/cli/diagnostics/CompilerRulePresentation.hpp>
#include <vix/cli/diagnostics/SanitizerDiagnostic.hpp>
#include <vix/cli/diagnostics/Diagnostic.hpp>
#include <vix/cli/diagnostics/Presentation.hpp>
#include <vix/cli/errors/ClangGccParser.hpp>

#include <cstdlib>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>

namespace d = vix::cli::diagnostics;
namespace e = vix::cli::errors;

static void require(bool condition, const char *message)
{ if (!condition) throw std::runtime_error(message); }

int main()
{
  try
  {
    e::CompilerError compatibility;
    compatibility.file = "unavailable.cpp";
    compatibility.line = 8;
    std::ostringstream compatibleOutput;
    auto *previousOutput = std::cerr.rdbuf(compatibleOutput.rdbuf());
    d::present_compiler_rule(compatibility, "reported issue", "check types");
    std::cerr.rdbuf(previousOutput);
    require(compatibleOutput.str().find("--> unavailable.cpp:8\n") != std::string::npos &&
      compatibleOutput.str().find("unavailable.cpp:8:1") == std::string::npos,
      "compiler compatibility boundary invented a column");
    d::ReportInspection recovering;
    recovering.status = d::ReportStatus::corroborated;
    recovering.evidence = "directory with spaces/main.cpp:2:59: runtime error: signed integer overflow\n"
      "other.cpp:7: runtime error: signed integer overflow\n";
    for (std::size_t pos = 0; (pos = recovering.evidence.find("runtime error:", pos)) != std::string::npos; ++pos)
      recovering.findings.push_back({pos, recovering.evidence.find('\n', pos) - pos});
    const auto recovered = d::sanitizer_diagnostics(recovering, d::SanitizerKind::undefined);
    require(recovered.findings[0].title == "signed integer overflow", "UBSan title is not concise");
    require(recovered.findings.size() == 2 && recovered.complete, "recovering reports lost");
    require(recovered.findings[0].identity == "runtime.undefined_signed_overflow" &&
      recovered.findings[0].primary->column == 59 &&
      recovered.findings[0].primary->file == "directory with spaces/main.cpp" &&
      !recovered.findings[1].primary->column, "reported coordinates changed");
    recovering.status = d::ReportStatus::malformed;
    require(d::sanitizer_diagnostics(recovering, d::SanitizerKind::undefined).findings.empty(),
      "uncorroborated report was diagnosed");
    d::ReportInspection asan;
    asan.status = d::ReportStatus::corroborated;
    asan.evidence = "ERROR: AddressSanitizer: heap-use-after-free\n"
      " #0 in main /directory with spaces/main.cpp:5:10\nfreed by thread T0 here:\n #0 /libsanitizer/asan_new_delete.cpp:190\n #1 main.cpp:4:3\n"
      "previously allocated by thread T0 here:\n #0 main.cpp:3:3\n";
    asan.findings.push_back({0, asan.evidence.find('\n')});
    const auto addressed = d::sanitizer_diagnostics(asan, d::SanitizerKind::address);
    require(addressed.findings.size() == 1 && addressed.findings[0].related.size() == 2 &&
      addressed.findings[0].primary->file == "/directory with spaces/main.cpp" &&
      addressed.findings[0].title == "use of freed heap memory" &&
      addressed.findings[0].related[0].location.line == 4 &&
      addressed.findings[0].related[0].location.role == "deallocation" &&
      addressed.findings[0].related[1].location.role == "allocation", "ASan roles lost");
    d::ReportInspection nullReport;
    nullReport.status = d::ReportStatus::corroborated;
    nullReport.evidence = "main.cpp:5:3: runtime error: store to null pointer of type 'int'\n";
    const auto nullTitle = nullReport.evidence.find("runtime error:");
    nullReport.findings.push_back({nullTitle, nullReport.evidence.size() - nullTitle - 1});
    const auto nullFinding = d::sanitizer_diagnostics(nullReport, d::SanitizerKind::undefined);
    require(nullFinding.findings.size() == 1 &&
      nullFinding.findings[0].title == "null pointer access" &&
      nullFinding.findings[0].identity == "runtime.null_pointer_access",
      "corroborated UBSan null pointer evidence lost its identity");
    d::ReportInspection overflowReport;
    overflowReport.status = d::ReportStatus::corroborated;
    overflowReport.evidence = "ERROR: AddressSanitizer: heap-buffer-overflow\n";
    overflowReport.findings.push_back({0, overflowReport.evidence.size() - 1});
    const auto overflowFinding = d::sanitizer_diagnostics(overflowReport, d::SanitizerKind::address);
    require(overflowFinding.findings.size() == 1 &&
      overflowFinding.findings[0].title == "heap buffer overflow" &&
      overflowFinding.findings[0].identity == "runtime.heap_buffer_overflow",
      "corroborated ASan heap overflow evidence lost its identity");
    d::ReportInspection divisionReport;
    divisionReport.status = d::ReportStatus::corroborated;
    divisionReport.evidence = "main.cpp:4:8: runtime error: division by zero\n";
    const auto divisionTitle = divisionReport.evidence.find("runtime error:");
    divisionReport.findings.push_back({divisionTitle, divisionReport.evidence.size() - divisionTitle - 1});
    const auto divided = d::sanitizer_diagnostics(divisionReport, d::SanitizerKind::undefined);
    require(divided.findings.size() == 1 &&
      divided.findings[0].identity == "runtime.division_by_zero" &&
      divided.findings[0].primary->line == 4,
      "corroborated UBSan division evidence lost its identity or location");
    struct SanitizerCase
    {
      const char *evidence;
      d::SanitizerKind kind;
      const char *identity;
      const char *detail;
    };
    const SanitizerCase newCases[] = {
      {"ERROR: AddressSanitizer: stack-buffer-overflow\nREAD of size 4 at 0x1\n"
       " #0 main main.cpp:8\n", d::SanitizerKind::address,
       "runtime.stack_buffer_overflow", "READ of size 4"},
      {"ERROR: AddressSanitizer: global-buffer-overflow\nWRITE of size 1 at 0x1\n"
       " #0 main main.cpp:8\n", d::SanitizerKind::address,
       "runtime.global_buffer_overflow", "WRITE of size 1"},
      {"ERROR: AddressSanitizer: attempting double-free on 0x1\n"
       " #0 main main.cpp:8\nfreed by thread T0 here:\n #0 main main.cpp:7\n",
       d::SanitizerKind::address, "runtime.double_free", "double free"},
      {"ERROR: AddressSanitizer: attempting free on address which was not malloc()-ed: 0x1\n"
       " #0 main main.cpp:8\n", d::SanitizerKind::address,
       "runtime.invalid_free", "invalid free"},
      {"ERROR: AddressSanitizer: alloc-dealloc-mismatch (operator new vs free) on 0x1\n"
       " #0 main main.cpp:8\n", d::SanitizerKind::address,
       "runtime.allocation_deallocation_mismatch", "operator new vs free"},
      {"ERROR: AddressSanitizer: stack-use-after-scope\n #0 main main.cpp:8\n",
       d::SanitizerKind::address, "runtime.stack_use_after_scope", "stack object"},
      {"ERROR: LeakSanitizer: detected memory leaks\n"
       "Direct leak of 16 byte(s) in 1 object(s) allocated from:\n #0 main main.cpp:8\n",
       d::SanitizerKind::address, "runtime.memory_leak", "16 byte(s)"},
      {"main.cpp:8:4: runtime error: index 2 out of bounds for type 'int [2]'\n",
       d::SanitizerKind::undefined, "runtime.array_index_out_of_bounds", "index 2"},
      {"main.cpp:8:4: runtime error: division of -2147483648 by -1 cannot be represented in type 'int'\n",
       d::SanitizerKind::undefined, "runtime.signed_division_overflow", "-2147483648"},
      {"main.cpp:8:4: runtime error: shift exponent 32 is too large for 32-bit type 'int'\n",
       d::SanitizerKind::undefined, "runtime.shift_exponent_too_large", "32-bit"},
      {"main.cpp:8:4: runtime error: shift exponent -1 is negative\n",
       d::SanitizerKind::undefined, "runtime.negative_shift_exponent", "-1"},
      {"main.cpp:8:4: runtime error: load of misaligned address 0x1 for type 'int', which requires 4 byte alignment\n",
       d::SanitizerKind::undefined, "runtime.misaligned_access", "4 byte alignment"},
      {"main.cpp:8:4: runtime error: load of value 2, which is not a valid value for type 'bool'\n",
       d::SanitizerKind::undefined, "runtime.invalid_bool_representation", "value 2"},
    };
    for (const auto &item : newCases)
    {
      d::ReportInspection sample;
      sample.status = d::ReportStatus::corroborated;
      sample.evidence = item.evidence;
      const auto end = sample.evidence.find('\n');
      const auto marker = item.kind == d::SanitizerKind::undefined ?
        sample.evidence.find("runtime error:") : sample.evidence.find("ERROR:");
      sample.findings.push_back({marker, end - marker});
      const auto classified = d::sanitizer_diagnostics(sample, item.kind);
      require(classified.complete && classified.findings.size() == 1 &&
        classified.findings[0].identity == item.identity,
        "corroborated sanitizer category was not classified");
      if (std::string_view{item.detail}.find(' ') != std::string_view::npos &&
          classified.findings[0].title.find(item.detail) == std::string::npos)
      {
        bool retained = false;
        for (const auto &note : classified.findings[0].notes)
          retained = retained || note.find(item.detail) != std::string::npos;
        require(retained, "sanitizer report detail was discarded");
      }
      sample.status = d::ReportStatus::missing;
      require(d::sanitizer_diagnostics(sample, item.kind).findings.empty(),
        "uncorroborated sanitizer text acquired a specific identity");
    }
    d::ReportInspection sdkReport;
    sdkReport.status = d::ReportStatus::corroborated;
    sdkReport.evidence = "ERROR: AddressSanitizer: stack-buffer-overflow\n"
      " #0 print /sdk/include/vix/Print.hpp:180:3\n"
      " #1 main /project/main.cpp:12:5\n";
    sdkReport.findings.push_back({0, sdkReport.evidence.find('\n')});
    const auto selected = d::sanitizer_diagnostics(sdkReport,
      d::SanitizerKind::address, "/project");
    require(selected.findings.size() == 1 && selected.findings[0].primary &&
      selected.findings[0].primary->file == "/project/main.cpp" &&
      selected.findings[0].related.size() == 1 &&
      selected.findings[0].related[0].location.file == "/sdk/include/vix/Print.hpp" &&
      selected.findings[0].related[0].location.role == "actual detection site",
      "user call site selection discarded the sanitizer detection site");
    d::ReportInspection tsan;
    tsan.status = d::ReportStatus::corroborated;
    tsan.evidence = "WARNING: ThreadSanitizer: data race\n"
      " Read of size 4 at address:\n #0 read source.cpp:9\n"
      " Previous write of size 4 at address:\n #0 write source.cpp:4\n"
      " Thread T2 created by main thread at:\n #0 main source.cpp:2\n";
    tsan.findings.push_back({0, tsan.evidence.find('\n')});
    const auto raced = d::sanitizer_diagnostics(tsan, d::SanitizerKind::thread);
    require(raced.findings.size() == 1 && raced.findings[0].primary->line == 9 &&
      !raced.findings[0].primary->column && raced.findings[0].related.size() == 2 &&
      raced.findings[0].related[0].location.line == 4 &&
      raced.findings[0].related[0].location.role == "conflicting access" &&
      raced.findings[0].related[1].location.role == "thread creation", "TSan roles or unknown column lost");
    d::ReportInspection mutexReport;
    mutexReport.status = d::ReportStatus::corroborated;
    mutexReport.evidence =
      "WARNING: ThreadSanitizer: unlock of an unlocked mutex (or by a wrong thread) (pid=4)\n"
      " #0 pthread_cond_wait ../../../../src/libsanitizer/tsan_interceptors.cpp:1326\n"
      " #1 main /tmp/condvar_misuse.cpp:20\n";
    mutexReport.findings.push_back({0, mutexReport.evidence.find('\n')});
    const auto mutexFinding = d::sanitizer_diagnostics(mutexReport, d::SanitizerKind::thread);
    require(mutexFinding.findings.size() == 1 &&
      mutexFinding.findings[0].identity == "runtime.mutex_unlock_without_ownership" &&
      mutexFinding.findings[0].primary->file == "/tmp/condvar_misuse.cpp" &&
      mutexFinding.findings[0].primary->line == 20,
      "corroborated TSan mutex misuse lost its identity or source location");
    mutexReport.status = d::ReportStatus::malformed;
    require(d::sanitizer_diagnostics(mutexReport, d::SanitizerKind::thread).findings.empty(),
      "uncorroborated mutex report gained a semantic identity");
    d::ReportInspection orderReport;
    orderReport.status = d::ReportStatus::corroborated;
    orderReport.evidence =
      "WARNING: ThreadSanitizer: lock-order-inversion (potential deadlock) (pid=4)\n"
      "  Mutex M1 acquired here while holding mutex M0 in main thread:\n"
      " #0 pthread_mutex_lock ../../../../src/libsanitizer/tsan_interceptors.cpp:1424\n"
      " #1 main /tmp/lock_order.cpp:4\n"
      "  Mutex M0 acquired here while holding mutex M1 in main thread:\n"
      " #0 pthread_mutex_lock ../../../../src/libsanitizer/tsan_interceptors.cpp:1424\n"
      " #1 main /tmp/lock_order.cpp:5\n";
    orderReport.findings.push_back({0, orderReport.evidence.find('\n')});
    const auto inverted = d::sanitizer_diagnostics(orderReport, d::SanitizerKind::thread);
    require(inverted.findings.size() == 1 &&
      inverted.findings[0].identity == "runtime.lock_order_inversion" &&
      inverted.findings[0].title == "lock-order inversion" &&
      inverted.findings[0].primary->line == 4 &&
      inverted.findings[0].related.size() == 1 &&
      inverted.findings[0].related[0].location.line == 5 &&
      inverted.findings[0].related[0].location.role == "lock order B",
      "TSan lock-order report lost the two reported acquisition sites");
    require(d::catalog_is_unique(), "catalog duplicate or incomplete entry");
    for (const auto &entry : d::catalog)
    {
      require(entry.documentation == "diagnostics/" + std::string(entry.code),
        "catalog documentation slug does not match diagnostic identity");
      require(entry.provisional, "catalog assignment frozen without approval");
    }
    require(d::find_catalog_entry("compiler.missing_header") != nullptr, "missing catalog entry");
    require(d::find_catalog_entry("compiler.other") == nullptr, "unexpected exact match");
    require(d::fallback_entry(d::Category::compiler).code == "C0000", "wrong compiler fallback");
    require(d::find_catalog_entry("compiler.type_mismatch")->code == "C2002" &&
            d::find_catalog_entry("linker.duplicate_symbol")->code == "L2001" &&
            d::find_catalog_entry("runtime.thread_data_race")->code == "R3001",
            "provisional semantic mapping changed");

    d::Diagnostic diag;
    diag.identity = "compiler.syntax";
    diag.domainCode = "CompilerError";
    diag.origin = "GCC";
    diag.basis = d::ClaimBasis::backend_reported;
    diag.title = "expected primary-expression\nbefore ';'";
    diag.primary = d::SourceLocation{"main.cpp", 12, 9, 10,
                                      d::ClaimBasis::backend_reported, "primary",
                                      std::string("int x = ;"), true, {}};
    diag.related.push_back({d::SourceLocation{"header.hpp", 4, std::nullopt,
                                               std::nullopt, d::ClaimBasis::backend_reported,
                                               "candidate", std::nullopt, false, {}},
                            "candidate declared here"});
    diag.notes.push_back("type mismatch");
    diag.helps.push_back("check the expression");
    diag.evidence.push_back({"build.log", 20, 80, false});
    d::DiagnosticBatch batch;
    require(batch.add(diag), "valid diagnostic rejected");
    require(batch.complete && batch.findings.size() == 1, "batch state");
    std::ostringstream plain;
    d::present_diagnostic(diag, d::Category::compiler, plain,
                          {d::ColorMode::never, true});
    const std::string expected =
      "error[C2001]: expected primary-expression\n"
      "              before ';'\n"
      "  --> main.cpp:12:9\n"
      "   |\n"
      "12 | int x = ;\n"
      "   |         ^\n"
      "  = related (candidate): candidate declared here\n"
      "  --> header.hpp:4\n"
      "  = note: type mismatch\n"
      "  = help: check the expression\n"
      "  = origin: GCC\n"
      "  = issue: CompilerError\n"
      "  = basis: backend-reported\n"
      "  = evidence: build.log @20 +80 (incomplete)\n";
    require(plain.str() == expected, "plain renderer golden changed");

    d::Diagnostic labeled = diag;
    labeled.primary->inlineLabel = "expression\nneeds a value";
    labeled.related[0].location.sourceLine = "int candidate();";
    labeled.related[0].location.column = 5;
    labeled.related[0].location.byteColumnsVerified = true;
    labeled.related[0].location.inlineLabel = "candidate";
    std::ostringstream labeledOutput;
    d::present_diagnostic(labeled, d::Category::compiler, labeledOutput,
                          {d::ColorMode::never, false});
    const std::string labeledExpected =
      "error[C2001]: expected primary-expression\n"
      "              before ';'\n"
      "  --> main.cpp:12:9\n"
      "   |\n"
      "12 | int x = ;\n"
      "   |         ^  expression\n"
      "                needs a value\n"
      "  = related (candidate): candidate declared here\n"
      "  --> header.hpp:4:5\n"
      "  |\n"
      "4 | int candidate();\n"
      "  |     ^  candidate\n"
      "  = note: type mismatch\n"
      "  = help: check the expression\n";
    require(labeledOutput.str() == labeledExpected,
            "inline or related annotation lost");

    d::Diagnostic aligned;
    aligned.identity = "runtime.unrecognized";
    aligned.title = "runtime finding";
    aligned.related.push_back({d::SourceLocation{"a.cpp", 7, std::nullopt,
      std::nullopt, d::ClaimBasis::backend_reported, "allocation", std::nullopt, false, {}}, "allocation"});
    aligned.notes = {"first line\nsecond line"};
    aligned.helps = {"first help\nsecond help"};
    std::ostringstream alignedOutput;
    d::present_diagnostic(aligned, d::Category::runtime, alignedOutput,
      {d::ColorMode::never, false});
    require(alignedOutput.str() ==
      "error[R0000]: runtime finding\n"
      "  = related (allocation)\n  --> a.cpp:7\n"
      "  = note: first line\n          second line\n"
      "  = help: first help\n          second help\n",
      "multiline alignment or redundant related role changed");

    aligned.related[0].message = "first related line\nsecond related line";
    std::ostringstream relatedLines;
    d::present_diagnostic(aligned, d::Category::runtime, relatedLines,
      {d::ColorMode::never, false});
    require(relatedLines.str().find("  = related (allocation): first related line\n"
      "                          second related line") != std::string::npos,
      "related continuation does not align with its message");
    labeled.primary->column = 1;
    labeled.primary->endColumn = 4;
    std::ostringstream rangedLabel;
    d::present_diagnostic(labeled, d::Category::compiler, rangedLabel,
      {d::ColorMode::never, false});
    require(rangedLabel.str().find("   | ^~~  expression\n          needs a value") != std::string::npos,
      "range-width annotation continuation does not align");

    d::Diagnostic untrusted = diag;
    untrusted.title = "bad\033[31m title";
    untrusted.origin = "bad\033origin";
    untrusted.domainCode = "bad\033issue";
    untrusted.primary->file = "bad\033[31m.cpp";
    untrusted.primary->sourceLine = "int x = \033;";
    untrusted.primary->inlineLabel = "bad\033label";
    untrusted.related[0].location.role = "bad\033role";
    untrusted.notes = {"bad\033note"};
    untrusted.helps = {"bad\033help"};
    untrusted.evidence[0].source = "bad\033.log";
    std::ostringstream escaped;
    d::present_diagnostic(untrusted, d::Category::compiler, escaped,
                          {d::ColorMode::never, true});
    require(escaped.str().find('\033') == std::string::npos &&
            escaped.str().find("\\x1b") != std::string::npos,
            "untrusted control character reached plain output");

    std::ostringstream colored;
    d::present_diagnostic(diag, d::Category::compiler, colored,
                          {d::ColorMode::always, false});
#ifdef _WIN32
    char *savedNoColor = nullptr;
    std::size_t savedNoColorSize = 0;
    require(_dupenv_s(&savedNoColor, &savedNoColorSize, "NO_COLOR") == 0,
            "read NO_COLOR failed");
    const std::optional<std::string> priorNoColor = savedNoColor ?
      std::optional<std::string>(savedNoColor) : std::nullopt;
    std::free(savedNoColor);
#else
    const char *oldNoColor = std::getenv("NO_COLOR");
    const std::optional<std::string> priorNoColor = oldNoColor ?
      std::optional<std::string>(oldNoColor) : std::nullopt;
#endif
    const bool noColor = priorNoColor.has_value();
    const std::string coloredExpected =
      "\033[1;91merror[C2001]\033[0m: expected primary-expression\n"
      "              before ';'\n"
      "  \033[1;94m-->\033[0m main.cpp:12:9\n"
      "   \033[1;94m|\033[0m\n"
      "\033[1;94m12\033[0m \033[1;94m|\033[0m int x = ;\n"
      "   \033[1;94m|\033[0m         \033[1;91m^\033[0m\n"
      "  \033[1;94m= related (candidate):\033[0m candidate declared here\n"
      "  \033[1;94m-->\033[0m header.hpp:4\n"
      "  \033[1;94m= note:\033[0m type mismatch\n"
      "  \033[1;96m= help:\033[0m check the expression\n";
    if (!noColor)
      require(colored.str() == coloredExpected,
              "color renderer golden changed");
    else require(colored.str().find('\033') == std::string::npos, "NO_COLOR ignored");
#ifdef _WIN32
    require(_putenv_s("NO_COLOR", "1") == 0, "set NO_COLOR failed");
#else
    require(::setenv("NO_COLOR", "1", 1) == 0, "set NO_COLOR failed");
#endif
    std::ostringstream suppressed;
    d::present_diagnostic(diag, d::Category::compiler, suppressed,
                          {d::ColorMode::always, false});
    require(suppressed.str().find('\033') == std::string::npos,
            "NO_COLOR did not override explicit color");
#ifdef _WIN32
    require(_putenv_s("NO_COLOR", priorNoColor ? priorNoColor->c_str() : "") == 0,
            "restore NO_COLOR failed");
#else
    require(priorNoColor ? ::setenv("NO_COLOR", priorNoColor->c_str(), 1) == 0 :
                           ::unsetenv("NO_COLOR") == 0, "restore NO_COLOR failed");
#endif

    if (!priorNoColor)
    {
      aligned.severity = d::Severity::note;
      std::ostringstream noteColor;
      d::present_diagnostic(aligned, d::Category::runtime, noteColor,
        {d::ColorMode::always, false});
      require(noteColor.str().starts_with("\033[1;96mnote[R0000]\033[0m:"),
        "note severity must have a distinct non-error color");

      d::Diagnostic warning = diag;
      warning.severity = d::Severity::warning;
      std::ostringstream warningColor;
      d::present_diagnostic(warning, d::Category::compiler, warningColor,
        {d::ColorMode::always, false});
      require(warningColor.str().starts_with("\033[1;93mwarning[C2001]\033[0m:") &&
              warningColor.str().find("\033[1;93m^\033[0m") != std::string::npos,
        "warning heading and underline must share the warning color");
    }

    d::Diagnostic pathFinding = diag;
    const auto original = (std::filesystem::current_path() / "directory with spaces" /
                           "main.cpp").string();
    pathFinding.primary->file = original;
    std::ostringstream relativePath;
    d::present_diagnostic(pathFinding, d::Category::compiler, relativePath,
      {d::ColorMode::never, false});
    require(relativePath.str().find("--> directory with spaces/main.cpp:12:9") != std::string::npos &&
            pathFinding.primary->file == original,
      "project-relative display changed diagnostic evidence or lost spaces");
    std::ostringstream verbosePath;
    d::present_diagnostic(pathFinding, d::Category::compiler, verbosePath,
      {d::ColorMode::never, true});
    require(verbosePath.str().find("--> " + original + ":12:9") != std::string::npos,
      "verbose display lost original source path");

    const auto savedDirectory = std::filesystem::current_path();
    const auto fixture = std::filesystem::temp_directory_path() /
      ("vix-diagnostic-path-" + std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto nativeFixtureRoot = fixture / "project";
    std::filesystem::create_directories(nativeFixtureRoot / "nested");
    std::filesystem::create_directories(nativeFixtureRoot / "src");
    std::ofstream(nativeFixtureRoot / "vix.toml") << "[project]\nname = \"example\"\n";
    std::filesystem::create_directory_symlink(nativeFixtureRoot / "src", nativeFixtureRoot / "aliased");
    std::filesystem::current_path(nativeFixtureRoot / "nested");
    pathFinding.primary->file = (nativeFixtureRoot / "aliased" / "main.cpp").string();
    std::ostringstream nativePath;
    d::present_diagnostic(pathFinding, d::Category::compiler, nativePath,
      {d::ColorMode::never, false});
    require(nativePath.str().find("--> src/main.cpp:12:9") != std::string::npos,
      "nested native invocation or symlinked source path was not project-relative");
    pathFinding.primary->file = (fixture / "outside.hpp").string();
    std::ostringstream externalPath;
    d::present_diagnostic(pathFinding, d::Category::compiler, externalPath,
      {d::ColorMode::never, false});
    require(externalPath.str().find("--> " + pathFinding.primary->file + ":12:9") !=
              std::string::npos,
      "external source path lost its full identity");
    std::filesystem::current_path(savedDirectory);
    std::filesystem::remove_all(fixture);

    d::Diagnostic compilerNote = diag;
    compilerNote.related = {{d::SourceLocation{"main.cpp", std::nullopt, std::nullopt,
      std::nullopt, d::ClaimBasis::backend_reported, "compiler note", std::nullopt,
      false, {}}, "In instantiation of T = int"},
      {d::SourceLocation{"main.cpp", 20, 4, std::nullopt,
      d::ClaimBasis::backend_reported, "compiler note", std::nullopt,
      false, {}}, "required from here"}};
    std::ostringstream noteDisplay;
    d::present_diagnostic(compilerNote, d::Category::compiler, noteDisplay,
      {d::ColorMode::never, false});
    require(noteDisplay.str().find("= note: In instantiation of T = int\n") != std::string::npos &&
            noteDisplay.str().find("= note: required from here\n  --> main.cpp:20:4") != std::string::npos &&
            noteDisplay.str().find("--> main.cpp\n") == std::string::npos,
      "compiler note display dropped a location or repeated a redundant file-only location");

    d::Diagnostic unknown;
    unknown.identity = "compiler.unknown_backend";
    unknown.title = "backend rejected translation unit";
    unknown.primary = d::SourceLocation{"generated.cpp", 8, std::nullopt,
                                        std::nullopt, d::ClaimBasis::backend_reported,
                                        "", std::nullopt, false, {}};
    std::ostringstream fallback;
    d::present_diagnostic(unknown, d::Category::compiler, fallback,
                          {d::ColorMode::never, false});
    require(fallback.str() ==
      "error[C0000]: backend rejected translation unit\n  --> generated.cpp:8\n",
      "unknown column gained invented precision");
    unknown.primary->column = 99;
    unknown.primary->basis = d::ClaimBasis::inferred;
    unknown.primary->sourceLine = "x";
    unknown.primary->byteColumnsVerified = true;
    std::ostringstream inferred;
    d::present_diagnostic(unknown, d::Category::compiler, inferred,
                          {d::ColorMode::never, false});
    require(inferred.str().find('^') == std::string::npos,
            "inferred location gained a caret");

    // These coordinates and lines come from the Phase 1/2 native compiler
    // capture and original UBSan report, not from heuristic source search.
    const std::string capturedSyntax =
      "/tmp/main.cpp:4:3: error: expected ',' or ';' before 'return'\n"
      "    4 |   return value;\n"
      "      |   ^~~~~~\n";
    const auto syntax = e::ClangGccParser::parse_bounded(capturedSyntax);
    require(syntax.complete && syntax.errors.size()==1 &&
            syntax.errors[0].line==4 && syntax.errors[0].column==3,
            "captured compiler coordinate changed");
    d::Diagnostic compilerEvidence;
    compilerEvidence.identity="compiler.syntax";
    compilerEvidence.title=syntax.errors[0].message;
    compilerEvidence.primary=d::SourceLocation{"main.cpp",4,3,std::nullopt,
      d::ClaimBasis::backend_reported,"primary",std::string("  return value;"),true,{}};
    std::ostringstream capturedRender;
    d::present_diagnostic(compilerEvidence,d::Category::compiler,capturedRender,
                          {d::ColorMode::never,false});
    require(capturedRender.str()==
      "error[C2001]: expected ',' or ';' before 'return'\n"
      "  --> main.cpp:4:3\n"
      "  |\n"
      "4 |   return value;\n"
      "  |   ^\n", "captured compiler golden changed");
    d::Diagnostic ubsan;
    ubsan.identity="runtime.unrecognized";
    ubsan.title="sanitizer reported signed integer overflow";
    ubsan.primary=d::SourceLocation{"main.cpp",2,59,std::nullopt,
      d::ClaimBasis::backend_reported,"primary",std::nullopt,false,{}};
    std::ostringstream ubsanRender;
    d::present_diagnostic(ubsan,d::Category::runtime,ubsanRender,
                          {d::ColorMode::never,false});
    require(ubsanRender.str()==
      "error[R0000]: sanitizer reported signed integer overflow\n"
      "  --> main.cpp:2:59\n", "UBSan column 59 not preserved");

    d::Diagnostic longText = diag;
    longText.title.assign(4097, 'x');
    d::DiagnosticBatch limited;
    require(!limited.add(longText) && !limited.complete, "oversized title accepted");
    require(!limited.add(diag, {.findings = 0}) && limited.findings.empty(),
            "finding cap ignored");

    const std::string raw = "/tmp/a.cpp:7: error: no column\n";
    const auto old = e::ClangGccParser::parse(raw);
    const auto bounded = e::ClangGccParser::parse_bounded(raw);
    require(old.size() == 1 && old[0].column == 1, "legacy parser behavior changed");
    require(bounded.complete && bounded.errors.size() == 1 && bounded.errors[0].column == 0,
            "bounded parser invented a column");

    const std::string repeated(10000, 'x');
    const auto oversize = e::ClangGccParser::parse_bounded(
      "/tmp/a.cpp:1:1: error: " + repeated + "\n");
    require(!oversize.complete && oversize.errors.empty(), "long line not rejected");
    std::string many;
    for (int i = 0; i < 10000; ++i)
      many += "/tmp/a.cpp:2:3: error: problem\n";
    const auto capped = e::ClangGccParser::parse_bounded(many);
    require(!capped.complete && capped.errors.size() == 64,
            "10k-error cap or completeness failed");
    const auto shortInput = e::ClangGccParser::parse_bounded(many, {.inputBytes = 100});
    require(!shortInput.complete, "input cap not reported");
    const auto overflowCoordinate = e::ClangGccParser::parse_bounded(
      "/tmp/a.cpp:999999999999999999999:3: error: bad coordinate\n");
    require(!overflowCoordinate.complete && overflowCoordinate.errors.empty(),
            "overflowing coordinate was accepted or threw");

    e::BoundedParseLimits compilerOptions;
    compilerOptions.includeWarnings = true;
    compilerOptions.includeRelatedNotes = true;
    const auto compilerBatch = e::ClangGccParser::parse_bounded(
      "main.cpp:4:3: warning: 'unused' defined but not used\n"
      "main.cpp:7:9: error: no matching function for call to 'f(int)'\n"
      "header.hpp:2:5: note: candidate: void f(double)\n",
      compilerOptions);
    require(compilerBatch.complete && compilerBatch.errors.size() == 2 &&
            compilerBatch.errors[0].severity == "warning" &&
            compilerBatch.errors[1].severity == "error" &&
            compilerBatch.errors[1].relatedNotes.size() == 1 &&
            compilerBatch.errors[1].relatedNotes[0].file == "header.hpp" &&
            compilerBatch.errors[1].relatedNotes[0].column == 5,
            "bounded compiler warning or related note lost");
  }
  catch (const std::exception &ex)
  {
    std::cerr << "DiagnosticFoundationsTests: " << ex.what() << '\n';
    return 1;
  }
}
