#ifndef VIX_CLI_BUILD_ELF_DYNAMIC_INFO_HPP
#define VIX_CLI_BUILD_ELF_DYNAMIC_INFO_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace vix::cli::build
{
  struct ElfDynamicInfo
  {
    std::vector<std::string> needed;
    std::vector<std::string> searchPaths;
  };

  // Inspect the linker's actual dynamic dependencies. This reader currently
  // qualifies Linux x86-64 ELF; callers retain a truthful fallback elsewhere.
  std::optional<ElfDynamicInfo> inspect_elf_dynamic(
      const std::filesystem::path &binary, std::string &diagnostic);
}

#endif
