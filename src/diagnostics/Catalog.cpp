#include <vix/cli/diagnostics/Catalog.hpp>

namespace vix::cli::diagnostics
{
  namespace
  {
    char category_letter(Category category) noexcept
    {
      switch (category)
      {
      case Category::compiler: return 'C';
      case Category::linker: return 'L';
      case Category::runtime: return 'R';
      case Category::build: return 'B';
      case Category::manifest: return 'M';
      case Category::package: return 'P';
      case Category::registry: return 'G';
      case Category::toolchain: return 'T';
      case Category::arguments: return 'A';
      }
      return '?';
    }
  }

  const CatalogEntry *find_catalog_entry(std::string_view identity) noexcept
  {
    for (const auto &entry : catalog)
      if (entry.identity == identity) return &entry;
    return nullptr;
  }

  const CatalogEntry &fallback_entry(Category category) noexcept
  {
    for (const auto &entry : catalog)
      if (entry.category == category && entry.code.substr(1) == "0000") return entry;
    return catalog.front(); // exhaustive enum; defensive only
  }

  bool catalog_is_unique() noexcept
  {
    for (std::size_t i = 0; i < catalog.size(); ++i)
    {
      const auto &a = catalog[i];
      if (a.identity.empty() || a.code.size() != 5 || a.description.empty() ||
          a.documentation.empty() || a.permittedSeverities.empty() ||
          a.requiredEvidence.empty() || a.supportedSources.empty() ||
          a.helpPolicy.empty() || a.limitations.empty() ||
          a.code.front() != category_letter(a.category)) return false;
      for (std::size_t digit = 1; digit < a.code.size(); ++digit)
        if (a.code[digit] < '0' || a.code[digit] > '9') return false;
      for (std::size_t j = i + 1; j < catalog.size(); ++j)
        if (a.identity == catalog[j].identity || a.code == catalog[j].code) return false;
    }
    return true;
  }
} // namespace vix::cli::diagnostics
