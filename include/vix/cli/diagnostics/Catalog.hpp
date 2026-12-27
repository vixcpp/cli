#ifndef VIX_CLI_INTERNAL_DIAGNOSTIC_CATALOG_HPP
#define VIX_CLI_INTERNAL_DIAGNOSTIC_CATALOG_HPP
#include <vix/diagnostics/Catalog.hpp>
namespace vix::cli::diagnostics
{
  using vix::diagnostics::Category;
  using vix::diagnostics::CatalogEntry;
  using vix::diagnostics::catalog;
  using vix::diagnostics::find_catalog_entry;
  using vix::diagnostics::fallback_entry;
  using vix::diagnostics::catalog_is_unique;
}
#endif
