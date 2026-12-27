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

  // Documentation values are slugs for future website pages, not local files or emitted URLs.
  // All assigned numbers remain provisional until human catalog approval.
  // Published numbers must never be reused for a different meaning.
  inline constexpr std::array<CatalogEntry, 62> catalog{{
    {"compiler.unrecognized", "C0000", Category::compiler, "Compiler diagnostic", "diagnostics/C0000", true, "error|warning|note", "compiler finding without a supported narrower predicate", "GCC|Clang|MSVC", "retain compiler message and notes", "does not identify a C++ cause"},
    {"compiler.missing_header", "C1001", Category::compiler, "Header not found", "diagnostics/C1001", true, "error", "compiler reports a missing included header", "GCC|Clang|MSVC", "Check the reported header path and configured include directories.", "a missing file is not necessarily a missing dependency"},
    {"linker.unrecognized", "L0000", Category::linker, "Linker diagnostic", "diagnostics/L0000", true, "error|warning|note", "linker finding without a supported narrower predicate", "linker", "retain linker message", "does not identify the missing input"},
    {"linker.unresolved_symbol", "L1001", Category::linker, "Unresolved symbol", "diagnostics/L1001", true, "error", "linker reports undefined reference or symbol", "linker", "check definitions and link inputs", "does not prove which library is missing"},
    {"runtime.unrecognized", "R0000", Category::runtime, "Runtime diagnostic", "diagnostics/R0000", true, "error|warning|note", "observed failure without a supported narrower predicate", "process|corroborated sanitizer report", "retain original evidence", "does not establish a specific cause"},
    {"build.unrecognized", "B0000", Category::build, "Build diagnostic", "diagnostics/B0000", true, "error|warning|note", "build failure without a supported narrower predicate", "Vix|CMake|Ninja", "retain backend evidence", "may wrap a more specific nested failure"},
    {"manifest.unrecognized", "M0000", Category::manifest, "Manifest diagnostic", "diagnostics/M0000", true, "error|warning|note", "manifest issue without a supported narrower predicate", "Vix parser", "retain parser issue", "does not identify the field"},
    {"manifest.toml_syntax_error", "M1001", Category::manifest, "Malformed TOML syntax", "diagnostics/M1001", true, "error", "TOML parser reports a syntax error", "Vix parser", "correct the reported syntax", "does not prove intent"},
    {"package.unrecognized", "P0000", Category::package, "Package diagnostic", "diagnostics/P0000", true, "error|warning|note", "package issue without a supported narrower predicate", "Vix package resolver", "retain resolver issue", "does not identify a particular package"},
    {"registry.unrecognized", "G0000", Category::registry, "Acquisition diagnostic", "diagnostics/G0000", true, "error|warning|note", "acquisition or Registry issue without a supported narrower predicate", "Vix acquisition|Registry", "retain domain issue", "does not imply a Git failure"},
    {"toolchain.unrecognized", "T0000", Category::toolchain, "Toolchain diagnostic", "diagnostics/T0000", true, "error|warning|note", "toolchain issue without a supported narrower predicate", "Vix tool discovery", "retain discovery issue", "does not identify a missing executable"},
    {"arguments.unrecognized", "A0000", Category::arguments, "CLI argument diagnostic", "diagnostics/A0000", true, "error|warning|note", "argument issue without a supported narrower predicate", "Vix argument parser", "show valid command scope", "does not imply a build failure"},
    {"compiler.syntax", "C2001", Category::compiler, "Compiler syntax error", "diagnostics/C2001", true, "error", "compiler reports a supported syntax form", "GCC|Clang|MSVC", "Inspect the reported token and nearby syntax.", "a following syntax error may cascade"},
    {"compiler.type_mismatch", "C2002", Category::compiler, "Type mismatch", "diagnostics/C2002", true, "error", "compiler reports invalid conversion, narrowing, or incompatible source and destination types", "GCC|Clang", "Review the source and destination types reported by the compiler.", "does not infer programmer intent"},
    {"compiler.no_matching_overload", "C3001", Category::compiler, "No matching overload", "diagnostics/C3001", true, "error", "compiler reports no matching call or an invalid argument count", "GCC|Clang|MSVC", "Compare the call arguments with the reported candidates.", "may arise from templates or constraints"},
    {"compiler.template_argument_kind", "C4001", Category::compiler, "Template argument kind mismatch", "diagnostics/C4001", true, "error", "compiler says a template argument has the wrong type/value/template kind", "GCC|Clang", "compare the argument with the declared parameter kind", "does not cover argument count or constant-expression failures"},
    {"compiler.dependent_typename_missing", "C4002", Category::compiler, "Missing dependent typename", "diagnostics/C4002", true, "error", "compiler explicitly requires typename before a dependent type name", "GCC|Clang", "add typename at the reported dependent type name", "language-mode dependent; no suggestion from spelling alone"},
    {"compiler.template_substitution_rejected", "C4003", Category::compiler, "Template candidate rejected by substitution", "diagnostics/C4003", true, "error", "no-matching-call primary error with a related compiler note explicitly reporting substitution failure", "GCC|Clang", "inspect the reported candidate and substitution failure", "other candidates may also be nonviable; does not imply a constraint failure"},
    {"compiler.dependent_member_type_invalid", "C4004", Category::compiler, "Invalid instantiated dependent member type", "diagnostics/C4004", true, "error", "compiler reports an invalid nested type at an instantiation or substitution site", "GCC|Clang", "inspect the instantiated type and required nested type", "a later undeclared-name error may be independent and remains visible"},
    {"compiler.unused_warning", "C5001", Category::compiler, "Unused definition warning", "diagnostics/C5001", true, "warning", "compiler reports a definition not used", "GCC|Clang", "Use or remove the reported definition if appropriate.", "warning policy is compiler-dependent"},
    {"compiler.undeclared_name", "C1002", Category::compiler, "Undeclared name", "diagnostics/C1002", true, "error", "compiler reports an identifier not declared in scope", "GCC|Clang|MSVC", "Check the identifier's spelling, declaration, and scope.", "does not prove which header is required"},
    {"compiler.invalid_type_name", "C1003", Category::compiler, "Unknown type name", "diagnostics/C1003", true, "error", "compiler explicitly reports that a name is not a type", "GCC|Clang", "Check the reported name and the required type declaration.", "does not prove that a header is missing"},
    {"compiler.read_only_assignment", "C2003", Category::compiler, "Assignment to read-only object", "diagnostics/C2003", true, "error", "compiler explicitly reports an assignment to a read-only or const-qualified object", "GCC|Clang", "Review the reported declaration and assignment.", "does not infer whether mutation was intended"},
    {"compiler.static_assertion", "C2004", Category::compiler, "Failed static assertion", "diagnostics/C2004", true, "error", "compiler explicitly reports a failed static assertion", "GCC|Clang|MSVC", "Inspect the reported assertion and evaluated condition.", "does not infer a corrective source edit"},
    {"compiler.preprocessor_error", "C2005", Category::compiler, "Preprocessor error directive", "diagnostics/C2005", true, "error", "compiler error is reported on a source line containing an explicit #error directive", "GCC|Clang", "Review the directive and the condition that selected it.", "does not infer why the directive was reached"},
    {"compiler.redefinition", "C2006", Category::compiler, "Redefinition in a translation unit", "diagnostics/C2006", true, "error", "compiler explicitly reports a redefinition in one translation unit", "GCC|Clang", "Inspect both compiler-reported declarations or definitions.", "does not identify a link-time duplicate symbol"},
    {"compiler.ambiguous_overload", "C3002", Category::compiler, "Ambiguous overload", "diagnostics/C3002", true, "error", "compiler explicitly reports an ambiguous call or MSVC C2668", "GCC|Clang|MSVC", "Inspect the reported viable candidates and call arguments.", "does not choose an intended overload"},
    {"compiler.inaccessible_member", "C3003", Category::compiler, "Inaccessible member", "diagnostics/C3003", true, "error", "compiler explicitly reports private or protected member access", "GCC|Clang|MSVC", "Review the reported access level and calling scope.", "does not imply that access should be made public"},
    {"compiler.deleted_function", "C3004", Category::compiler, "Use of deleted function", "diagnostics/C3004", true, "error", "compiler explicitly reports a call or use of a deleted function or constructor", "GCC|Clang|MSVC", "Inspect the compiler-reported deleted declaration and call.", "does not imply that moving or copying is intended"},
    {"compiler.invalid_override", "C3005", Category::compiler, "Invalid override", "diagnostics/C3005", true, "error", "compiler explicitly reports that an override-marked member does not override a virtual function", "GCC|Clang|MSVC", "Compare the member signature with the reported virtual base declaration.", "does not infer the intended signature"},
    {"compiler.invalid_member_access", "C3006", Category::compiler, "Invalid member access", "diagnostics/C3006", true, "error", "compiler explicitly reports member access on a non-class type", "GCC|Clang", "Inspect the compiler-reported base type and member expression.", "does not infer which type or member was intended"},
    {"compiler.constraint_unsatisfied", "C4005", Category::compiler, "Unsatisfied C++ constraint", "diagnostics/C4005", true, "error", "compiler candidate notes explicitly report an unsatisfied constraint", "GCC|Clang", "Inspect the failed constraint, deduced types, and candidate notes.", "does not equate every deduction failure with a constraint failure"},
    {"linker.duplicate_symbol", "L2001", Category::linker, "Duplicate symbol", "diagnostics/L2001", true, "error", "linker reports multiple definitions", "linker", "check definitions and object inputs", "may involve generated objects"},
    {"runtime.address_use_after_free", "R1004", Category::runtime, "Use of freed heap memory", "diagnostics/R1004", true, "error", "corroborated heap-use-after-free report", "AddressSanitizer", "review ownership and lifetime", "same-privilege child may forge report artifacts"},
    {"runtime.stack_buffer_overflow", "R1003", Category::runtime, "Stack buffer overflow", "diagnostics/R1003", true, "error", "corroborated stack-buffer-overflow report", "AddressSanitizer", "check the reported stack object and access bounds", "does not infer the intended index"},
    {"runtime.global_buffer_overflow", "R1005", Category::runtime, "Global buffer overflow", "diagnostics/R1005", true, "error", "corroborated global-buffer-overflow report", "AddressSanitizer", "check the reported global object and access bounds", "does not infer the intended index"},
    {"runtime.double_free", "R1006", Category::runtime, "Double free", "diagnostics/R1006", true, "error", "corroborated AddressSanitizer double-free report", "AddressSanitizer", "review ownership and the first deallocation", "an allocator abort alone is insufficient"},
    {"runtime.invalid_free", "R1007", Category::runtime, "Invalid free", "diagnostics/R1007", true, "error", "corroborated AddressSanitizer bad-free report", "AddressSanitizer", "free only an address returned by the matching allocator", "an allocator abort alone is insufficient"},
    {"runtime.allocation_deallocation_mismatch", "R1008", Category::runtime, "Allocation and deallocation mismatch", "diagnostics/R1008", true, "error", "corroborated alloc-dealloc-mismatch report", "AddressSanitizer", "match the allocation and deallocation mechanisms reported by the runtime", "does not infer the intended ownership model"},
    {"runtime.stack_use_after_scope", "R1009", Category::runtime, "Stack use after scope", "diagnostics/R1009", true, "error", "corroborated stack-use-after-scope report", "AddressSanitizer", "avoid using an object after its scope ends", "does not infer an alternative lifetime"},
    {"runtime.memory_leak", "R1010", Category::runtime, "Memory leak", "diagnostics/R1010", true, "error", "corroborated LeakSanitizer leak report", "LeakSanitizer", "review ownership of the reported allocations", "not every allocation is a leak"},
    {"runtime.undefined_signed_overflow", "R2001", Category::runtime, "Signed integer overflow", "diagnostics/R2001", true, "error", "corroborated signed integer overflow report", "UndefinedBehaviorSanitizer", "check bounds before arithmetic", "combined-mode report transport may be absent"},
    {"runtime.thread_data_race", "R3001", Category::runtime, "Data race", "diagnostics/R3001", true, "error|warning", "corroborated data race report", "ThreadSanitizer", "synchronize conflicting accesses", "TSan availability depends on host"},
    {"runtime.mutex_unlock_without_ownership", "R3002", Category::runtime, "Mutex unlock without ownership", "diagnostics/R3002", true, "error|warning", "corroborated TSan report of unlock of an unlocked mutex or unlock by a wrong thread", "ThreadSanitizer", "inspect the reported mutex operation and ownership", "TSan wording does not distinguish the two alternatives"},
    {"runtime.lock_order_inversion", "R3003", Category::runtime, "Lock-order inversion", "diagnostics/R3003", true, "error|warning", "corroborated TSan lock-order-inversion report", "ThreadSanitizer", "review both observed acquisition orders", "potential deadlock report does not prove an actual deadlock"},
    {"build.missing_cmake_lists", "B1001", Category::build, "Missing CMakeLists.txt", "diagnostics/B1001", true, "error", "CMake project configuration reports absent CMakeLists.txt", "CMake", "check project root", "applies to external or compatibility CMake routes"},
    {"toolchain.compiler_missing", "T1001", Category::toolchain, "Compiler unavailable", "diagnostics/T1001", true, "error", "compiler discovery reports missing executable", "Vix|CMake", "install/select compatible compiler", "does not establish C++ source failure"},
    {"manifest.missing", "M1002", Category::manifest, "Manifest missing", "diagnostics/M1002", true, "error", "Vix project requires absent vix.toml", "Vix project discovery", "create/select the project", "standalone source does not require manifest"},
    {"package.lock_missing", "P1001", Category::package, "Package lock missing", "diagnostics/P1001", true, "error", "locked package operation requires absent lock", "Vix package resolver", "generate/install lock", "does not prove content unavailable"},
    {"package.offline_content_missing", "P1002", Category::package, "Offline package content unavailable", "diagnostics/P1002", true, "error", "locked content unavailable offline", "Vix content store", "acquire while online", "does not prove lock invalid"},
    {"registry.invalid_directory", "G1001", Category::registry, "Invalid Registry routing configuration", "diagnostics/G1001", true, "error", "Registry routing directory invalid", "Vix Registry configuration", "correct route directory", "does not imply Git failure"},
    {"runtime.null_pointer_access", "R1001", Category::runtime, "Null pointer access", "diagnostics/R1001", true, "error", "corroborated load/store/member access through null", "UndefinedBehaviorSanitizer", "check the pointer before access", "SIGSEGV alone is insufficient"},
    {"runtime.heap_buffer_overflow", "R1002", Category::runtime, "Heap buffer overflow", "diagnostics/R1002", true, "error", "corroborated heap-buffer-overflow report", "AddressSanitizer", "check bounds and allocation size", "does not identify intended bounds"},
    {"runtime.program_aborted", "R4001", Category::runtime, "Program aborted", "diagnostics/R4001", true, "error", "child terminated by SIGABRT", "process wait status", "inspect application and retained stderr", "signal alone does not prove memory corruption"},
    {"runtime.segmentation_fault", "R4002", Category::runtime, "Segmentation fault", "diagnostics/R4002", true, "error", "child terminated by SIGSEGV without confirmed cause", "process wait status", "inspect sanitizer evidence if available", "signal alone does not prove null access"},
    {"runtime.division_by_zero", "R2002", Category::runtime, "Division by zero", "diagnostics/R2002", true, "error", "corroborated division by zero report", "UndefinedBehaviorSanitizer", "check denominator before division", "SIGFPE alone is insufficient"},
    {"runtime.array_index_out_of_bounds", "R2003", Category::runtime, "Array index out of bounds", "diagnostics/R2003", true, "error", "corroborated UBSan index and bound report", "UndefinedBehaviorSanitizer", "check the reported index against the reported bound", "does not establish a stack, heap, or global memory region"},
    {"runtime.signed_division_overflow", "R2004", Category::runtime, "Signed division overflow", "diagnostics/R2004", true, "error", "corroborated unrepresentable signed division report", "UndefinedBehaviorSanitizer", "check the signed minimum divided by minus one case", "distinct from division by zero"},
    {"runtime.shift_exponent_too_large", "R2005", Category::runtime, "Shift count exceeds operand width", "diagnostics/R2005", true, "error", "corroborated UBSan shift exponent exceeding type width", "UndefinedBehaviorSanitizer", "check the shift count against the reported operand width", "does not infer the intended shift"},
    {"runtime.negative_shift_exponent", "R2006", Category::runtime, "Negative shift count", "diagnostics/R2006", true, "error", "corroborated UBSan negative shift exponent report", "UndefinedBehaviorSanitizer", "check that the shift count is nonnegative", "does not infer the intended shift"},
    {"runtime.misaligned_access", "R2007", Category::runtime, "Misaligned access", "diagnostics/R2007", true, "error", "corroborated UBSan misaligned access report", "UndefinedBehaviorSanitizer", "respect the reported type alignment", "does not infer a safe cast"},
    {"runtime.invalid_bool_representation", "R2008", Category::runtime, "Invalid bool representation", "diagnostics/R2008", true, "error", "corroborated UBSan invalid bool value report", "UndefinedBehaviorSanitizer", "avoid reading a bool object with an invalid representation", "does not infer how the value was produced"},
  }};

  [[nodiscard]] const CatalogEntry *find_catalog_entry(std::string_view identity) noexcept;
  [[nodiscard]] const CatalogEntry &fallback_entry(Category category) noexcept;
  [[nodiscard]] bool catalog_is_unique() noexcept;
} // namespace vix::cli::diagnostics

#endif
