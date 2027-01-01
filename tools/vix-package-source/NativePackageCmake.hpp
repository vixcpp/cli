#ifndef VIX_CLI_NATIVE_PACKAGE_CMAKE_HPP
#define VIX_CLI_NATIVE_PACKAGE_CMAKE_HPP
#include <vix/engine/NativeProject.hpp>
#include <map>
#include <string>
#include <vector>

namespace vix::cli::project::native::detail
{
  struct NativePackageCmakeExport
  {
    std::string targets;
    std::string requirements;
    std::string installedAliases;
    std::vector<std::string> languages;
  };
  // Pure external compatibility output from the projected native source model.
  // Aliases describe public names, not another source/dependency graph. Throws
  // on unsupported semantics instead of delegating to handwritten build rules.
  [[nodiscard]] NativePackageCmakeExport project_native_package_cmake(
      const vix::engine::native::NativeProject &project,
      const std::map<std::string, std::string> &exports,
      const std::map<std::string, std::string> &imports,
      const std::map<std::string, std::string> &nativeImports = {});
}
#endif
