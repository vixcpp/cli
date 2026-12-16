#ifndef VIX_CLI_BUILD_ELF_DYNAMIC_INFO_HPP
#define VIX_CLI_BUILD_ELF_DYNAMIC_INFO_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vix::cli::build
{
  struct ElfDynamicInfo
  {
    std::vector<std::string> needed;
    std::vector<std::string> searchPaths;
    std::optional<std::string> soname;
    bool needs_library(std::string_view name) const;
    bool has_search_path(std::string_view path) const;
  };

  // Inspect the linker's actual dynamic dependencies. This reader currently
  // qualifies Linux x86-64 ELF; callers retain a truthful fallback elsewhere.
  std::optional<ElfDynamicInfo> inspect_elf_dynamic(
      const std::filesystem::path &binary, std::string &diagnostic);
}

#endif
