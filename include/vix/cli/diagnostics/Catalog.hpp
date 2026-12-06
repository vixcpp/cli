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
  };

  // All assigned numbers remain provisional until human catalog approval.
  // Published numbers must never be reused for a different meaning.
  inline constexpr std::array<CatalogEntry, 27> catalog{{
    {"compiler.unrecognized", "C0000", Category::compiler, "Compiler diagnostic", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"compiler.missing_header", "C0001", Category::compiler, "Header not found", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"linker.unrecognized", "L0000", Category::linker, "Linker diagnostic", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"linker.unresolved_symbol", "L0001", Category::linker, "Unresolved symbol", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"runtime.unrecognized", "R0000", Category::runtime, "Runtime diagnostic", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"build.unrecognized", "B0000", Category::build, "Build-system diagnostic", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"manifest.unrecognized", "M0000", Category::manifest, "Manifest diagnostic", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"manifest.toml_syntax_error", "M0001", Category::manifest, "Malformed TOML syntax", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"package.unrecognized", "P0000", Category::package, "Package diagnostic", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"registry.unrecognized", "G0000", Category::registry, "Registry diagnostic", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"toolchain.unrecognized", "T0000", Category::toolchain, "Toolchain diagnostic", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"arguments.unrecognized", "A0000", Category::arguments, "CLI argument diagnostic", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"compiler.syntax", "C0002", Category::compiler, "Compiler syntax error", "docs/engineering/vix-diagnostics-production-foundations.md", true},
    {"compiler.type_mismatch", "C0003", Category::compiler, "Type mismatch", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"compiler.no_matching_overload", "C0004", Category::compiler, "No matching overload", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"compiler.unused_warning", "C0005", Category::compiler, "Unused declaration warning", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"compiler.undeclared_name", "C0006", Category::compiler, "Undeclared name", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"linker.duplicate_symbol", "L0002", Category::linker, "Duplicate symbol", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"runtime.address_use_after_free", "R0001", Category::runtime, "AddressSanitizer use after free", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"runtime.undefined_signed_overflow", "R0002", Category::runtime, "UndefinedBehaviorSanitizer signed overflow", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"runtime.thread_data_race", "R0003", Category::runtime, "ThreadSanitizer data race", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"build.missing_cmake_lists", "B0001", Category::build, "Missing CMakeLists.txt", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"toolchain.compiler_missing", "T0001", Category::toolchain, "Compiler unavailable", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"manifest.missing", "M0002", Category::manifest, "Manifest missing", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"package.lock_missing", "P0001", Category::package, "Package lock missing", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"package.offline_content_missing", "P0002", Category::package, "Offline package content unavailable", "docs/engineering/vix-diagnostics-production-convergence.md", true},
    {"registry.invalid_directory", "G0001", Category::registry, "Invalid Registry directory", "docs/engineering/vix-diagnostics-production-convergence.md", true},
  }};

  [[nodiscard]] const CatalogEntry *find_catalog_entry(std::string_view identity) noexcept;
  [[nodiscard]] const CatalogEntry &fallback_entry(Category category) noexcept;
  [[nodiscard]] bool catalog_is_unique() noexcept;
} // namespace vix::cli::diagnostics

#endif
