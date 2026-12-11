#ifndef VIX_CLI_INTERNAL_DIAGNOSTIC_CATALOG_HPP
#define VIX_CLI_INTERNAL_DIAGNOSTIC_CATALOG_HPP

#include <array>
#include <string_view>

namespace vix::cli::diagnostics
{
  enum class Category { compiler, linker, runtime, build, manifest, package,
                        registry, toolchain, arguments };

  struct CatalogEntry
  {
    std::string_view identity;
    std::string_view code;
    Category category;
    std::string_view description;
    std::string_view documentation;
    bool provisional;
    std::string_view permittedSeverities;
    std::string_view requiredEvidence;
    std::string_view supportedSources;
    std::string_view helpPolicy;
    std::string_view limitations;
  };

  // All assigned numbers remain provisional until human catalog approval.
  // Published numbers must never be reused for a different meaning.
  inline constexpr std::array<CatalogEntry, 38> catalog{{
    {"compiler.unrecognized", "C0000", Category::compiler, "Compiler diagnostic", "docs/diagnostics/C0000.md", true, "error|warning|note", "compiler finding without a supported narrower predicate", "GCC|Clang", "retain compiler message and notes", "does not identify a C++ cause"},
    {"compiler.missing_header", "C1001", Category::compiler, "Header not found", "docs/diagnostics/C1001.md", true, "error", "compiler reports a missing included header", "GCC|Clang", "Check the reported header path and configured include directories.", "a missing file is not necessarily a missing dependency"},
    {"linker.unrecognized", "L0000", Category::linker, "Linker diagnostic", "docs/diagnostics/L0000.md", true, "error|warning|note", "linker finding without a supported narrower predicate", "linker", "retain linker message", "does not identify the missing input"},
    {"linker.unresolved_symbol", "L1001", Category::linker, "Unresolved symbol", "docs/diagnostics/L1001.md", true, "error", "linker reports undefined reference or symbol", "linker", "check definitions and link inputs", "does not prove which library is missing"},
    {"runtime.unrecognized", "R0000", Category::runtime, "Runtime diagnostic", "docs/diagnostics/R0000.md", true, "error|warning|note", "observed failure without a supported narrower predicate", "process|corroborated sanitizer report", "retain original evidence", "does not establish a specific cause"},
    {"build.unrecognized", "B0000", Category::build, "Build diagnostic", "docs/diagnostics/B0000.md", true, "error|warning|note", "build failure without a supported narrower predicate", "Vix|CMake|Ninja", "retain backend evidence", "may wrap a more specific nested failure"},
    {"manifest.unrecognized", "M0000", Category::manifest, "Manifest diagnostic", "docs/diagnostics/M0000.md", true, "error|warning|note", "manifest issue without a supported narrower predicate", "Vix parser", "retain parser issue", "does not identify the field"},
    {"manifest.toml_syntax_error", "M1001", Category::manifest, "Malformed TOML syntax", "docs/diagnostics/M1001.md", true, "error", "TOML parser reports a syntax error", "Vix parser", "correct the reported syntax", "does not prove intent"},
    {"package.unrecognized", "P0000", Category::package, "Package diagnostic", "docs/diagnostics/P0000.md", true, "error|warning|note", "package issue without a supported narrower predicate", "Vix package resolver", "retain resolver issue", "does not identify a particular package"},
    {"registry.unrecognized", "G0000", Category::registry, "Acquisition diagnostic", "docs/diagnostics/G0000.md", true, "error|warning|note", "acquisition or Registry issue without a supported narrower predicate", "Vix acquisition|Registry", "retain domain issue", "does not imply a Git failure"},
    {"toolchain.unrecognized", "T0000", Category::toolchain, "Toolchain diagnostic", "docs/diagnostics/T0000.md", true, "error|warning|note", "toolchain issue without a supported narrower predicate", "Vix tool discovery", "retain discovery issue", "does not identify a missing executable"},
    {"arguments.unrecognized", "A0000", Category::arguments, "CLI argument diagnostic", "docs/diagnostics/A0000.md", true, "error|warning|note", "argument issue without a supported narrower predicate", "Vix argument parser", "show valid command scope", "does not imply a build failure"},
    {"compiler.syntax", "C2001", Category::compiler, "Compiler syntax error", "docs/diagnostics/C2001.md", true, "error", "compiler reports a supported syntax form", "GCC|Clang", "Inspect the reported token and nearby syntax.", "a following syntax error may cascade"},
    {"compiler.type_mismatch", "C2002", Category::compiler, "Type mismatch", "docs/diagnostics/C2002.md", true, "error", "compiler reports invalid conversion or incompatible types", "GCC|Clang", "Review the source and destination types reported by the compiler.", "does not infer programmer intent"},
    {"compiler.no_matching_overload", "C3001", Category::compiler, "No matching overload", "docs/diagnostics/C3001.md", true, "error", "compiler reports no matching call", "GCC|Clang", "Compare the call arguments with the reported candidates.", "may arise from templates or constraints"},
    {"compiler.template_argument_kind", "C4001", Category::compiler, "Template argument kind mismatch", "docs/diagnostics/C4001.md", true, "error", "compiler says a template argument has the wrong type/value/template kind", "GCC|Clang", "compare the argument with the declared parameter kind", "does not cover argument count or constant-expression failures"},
    {"compiler.dependent_typename_missing", "C4002", Category::compiler, "Missing dependent typename", "docs/diagnostics/C4002.md", true, "error", "compiler explicitly requires typename before a dependent type name", "GCC|Clang", "add typename at the reported dependent type name", "language-mode dependent; no suggestion from spelling alone"},
    {"compiler.template_substitution_rejected", "C4003", Category::compiler, "Template candidate rejected by substitution", "docs/diagnostics/C4003.md", true, "error", "no-matching-call primary error with a related compiler note explicitly reporting substitution failure", "GCC|Clang", "inspect the reported candidate and substitution failure", "other candidates may also be nonviable; does not imply a constraint failure"},
    {"compiler.dependent_member_type_invalid", "C4004", Category::compiler, "Invalid instantiated dependent member type", "docs/diagnostics/C4004.md", true, "error", "compiler reports an invalid nested type at an instantiation or substitution site", "GCC|Clang", "inspect the instantiated type and required nested type", "a later undeclared-name error may be independent and remains visible"},
    {"compiler.unused_warning", "C5001", Category::compiler, "Unused definition warning", "docs/diagnostics/C5001.md", true, "warning", "compiler reports a definition not used", "GCC|Clang", "Use or remove the reported definition if appropriate.", "warning policy is compiler-dependent"},
    {"compiler.undeclared_name", "C1002", Category::compiler, "Undeclared name", "docs/diagnostics/C1002.md", true, "error", "compiler reports an identifier not declared in scope", "GCC|Clang", "Check the identifier's spelling, declaration, and scope.", "does not prove which header is required"},
    {"linker.duplicate_symbol", "L2001", Category::linker, "Duplicate symbol", "docs/diagnostics/L2001.md", true, "error", "linker reports multiple definitions", "linker", "check definitions and object inputs", "may involve generated objects"},
    {"runtime.address_use_after_free", "R1004", Category::runtime, "Use of freed heap memory", "docs/diagnostics/R1004.md", true, "error", "corroborated heap-use-after-free report", "AddressSanitizer", "review ownership and lifetime", "same-privilege child may forge report artifacts"},
    {"runtime.undefined_signed_overflow", "R2001", Category::runtime, "Signed integer overflow", "docs/diagnostics/R2001.md", true, "error", "corroborated signed integer overflow report", "UndefinedBehaviorSanitizer", "check bounds before arithmetic", "combined-mode report transport may be absent"},
    {"runtime.thread_data_race", "R3001", Category::runtime, "Data race", "docs/diagnostics/R3001.md", true, "error|warning", "corroborated data race report", "ThreadSanitizer", "synchronize conflicting accesses", "TSan availability depends on host"},
    {"runtime.mutex_unlock_without_ownership", "R3002", Category::runtime, "Mutex unlock without ownership", "docs/diagnostics/R3002.md", true, "error|warning", "corroborated TSan report of unlock of an unlocked mutex or unlock by a wrong thread", "ThreadSanitizer", "inspect the reported mutex operation and ownership", "TSan wording does not distinguish the two alternatives"},
    {"runtime.lock_order_inversion", "R3003", Category::runtime, "Lock-order inversion", "docs/diagnostics/R3003.md", true, "error|warning", "corroborated TSan lock-order-inversion report", "ThreadSanitizer", "review both observed acquisition orders", "potential deadlock report does not prove an actual deadlock"},
    {"build.missing_cmake_lists", "B1001", Category::build, "Missing CMakeLists.txt", "docs/diagnostics/B1001.md", true, "error", "CMake project configuration reports absent CMakeLists.txt", "CMake", "check project root", "applies to external or compatibility CMake routes"},
    {"toolchain.compiler_missing", "T1001", Category::toolchain, "Compiler unavailable", "docs/diagnostics/T1001.md", true, "error", "compiler discovery reports missing executable", "Vix|CMake", "install/select compatible compiler", "does not establish C++ source failure"},
    {"manifest.missing", "M1002", Category::manifest, "Manifest missing", "docs/diagnostics/M1002.md", true, "error", "Vix project requires absent vix.toml", "Vix project discovery", "create/select the project", "standalone source does not require manifest"},
    {"package.lock_missing", "P1001", Category::package, "Package lock missing", "docs/diagnostics/P1001.md", true, "error", "locked package operation requires absent lock", "Vix package resolver", "generate/install lock", "does not prove content unavailable"},
    {"package.offline_content_missing", "P1002", Category::package, "Offline package content unavailable", "docs/diagnostics/P1002.md", true, "error", "locked content unavailable offline", "Vix content store", "acquire while online", "does not prove lock invalid"},
    {"registry.invalid_directory", "G1001", Category::registry, "Invalid Registry routing configuration", "docs/diagnostics/G1001.md", true, "error", "Registry routing directory invalid", "Vix Registry configuration", "correct route directory", "does not imply Git failure"},
    {"runtime.null_pointer_access", "R1001", Category::runtime, "Null pointer access", "docs/diagnostics/R1001.md", true, "error", "corroborated load/store/member access through null", "UndefinedBehaviorSanitizer", "check the pointer before access", "SIGSEGV alone is insufficient"},
    {"runtime.heap_buffer_overflow", "R1002", Category::runtime, "Heap buffer overflow", "docs/diagnostics/R1002.md", true, "error", "corroborated heap-buffer-overflow report", "AddressSanitizer", "check bounds and allocation size", "does not identify intended bounds"},
    {"runtime.program_aborted", "R4001", Category::runtime, "Program aborted", "docs/diagnostics/R4001.md", true, "error", "child terminated by SIGABRT", "process wait status", "inspect application and retained stderr", "signal alone does not prove memory corruption"},
    {"runtime.segmentation_fault", "R4002", Category::runtime, "Segmentation fault", "docs/diagnostics/R4002.md", true, "error", "child terminated by SIGSEGV without confirmed cause", "process wait status", "inspect sanitizer evidence if available", "signal alone does not prove null access"},
    {"runtime.division_by_zero", "R2002", Category::runtime, "Division by zero", "docs/diagnostics/R2002.md", true, "error", "corroborated division by zero report", "UndefinedBehaviorSanitizer", "check denominator before division", "SIGFPE alone is insufficient"},
  }};

  [[nodiscard]] const CatalogEntry *find_catalog_entry(std::string_view identity) noexcept;
  [[nodiscard]] const CatalogEntry &fallback_entry(Category category) noexcept;
  [[nodiscard]] bool catalog_is_unique() noexcept;
} // namespace vix::cli::diagnostics

#endif
