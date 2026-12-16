#include <vix/cli/build/ElfDynamicInfo.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <vector>

#if defined(__linux__)
#include <elf.h>
#endif

namespace vix::cli::build
{
  bool ElfDynamicInfo::needs_library(std::string_view name) const
  {
    return std::find(needed.begin(), needed.end(), name) != needed.end();
  }

  bool ElfDynamicInfo::has_search_path(std::string_view path) const
  {
    for (const auto &listed : searchPaths)
    {
      std::size_t start = 0;
      while (start <= listed.size())
      {
        const auto end = listed.find(':', start);
        if (std::string_view{listed}.substr(start, end - start) == path)
          return true;
        if (end == std::string::npos) break;
        start = end + 1;
      }
    }
    return false;
  }

  namespace
  {
#if defined(__linux__)
    template <typename T>
    bool read_at(std::ifstream &input, std::uint64_t fileSize,
                 std::uint64_t offset, T &value)
    {
      if (offset > fileSize || sizeof(T) > fileSize - offset ||
          offset > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max()))
        return false;
      input.clear();
      input.seekg(static_cast<std::streamoff>(offset));
      input.read(reinterpret_cast<char *>(&value), sizeof(T));
      return static_cast<bool>(input);
    }

    bool read_string(std::ifstream &input, std::uint64_t fileSize,
                     std::uint64_t tableOffset, std::uint64_t tableSize,
                     std::uint64_t index, std::string &value)
    {
      if (index >= tableSize || tableOffset > fileSize ||
          tableSize > fileSize - tableOffset)
        return false;
      constexpr std::uint64_t maxString = 8192;
      const auto remaining = std::min(tableSize - index, maxString);
      input.clear();
      input.seekg(static_cast<std::streamoff>(tableOffset + index));
      value.clear();
      for (std::uint64_t i = 0; i < remaining; ++i)
      {
        char ch = 0;
        input.get(ch);
        if (!input) return false;
        if (ch == '\0') return true;
        value.push_back(ch);
      }
      return false;
    }
#endif
  }

  std::optional<ElfDynamicInfo> inspect_elf_dynamic(
      const std::filesystem::path &binary, std::string &diagnostic)
  {
#if !defined(__linux__)
    (void)binary;
    diagnostic = "automatic runtime bundling is not qualified on this platform";
    return std::nullopt;
#else
    std::ifstream input(binary, std::ios::binary | std::ios::ate);
    if (!input)
    {
      diagnostic = "cannot inspect the built executable's runtime dependencies";
      return std::nullopt;
    }
    const auto end = input.tellg();
    if (end < 0)
    {
      diagnostic = "cannot measure the built executable";
      return std::nullopt;
    }
    const auto fileSize = static_cast<std::uint64_t>(end);
    Elf64_Ehdr header{};
    if (!read_at(input, fileSize, 0, header) ||
        std::memcmp(header.e_ident, ELFMAG, SELFMAG) != 0 ||
        header.e_ident[EI_CLASS] != ELFCLASS64 ||
        header.e_ident[EI_DATA] != ELFDATA2LSB ||
#if defined(__x86_64__)
        header.e_machine != EM_X86_64 ||
#elif defined(__aarch64__)
        header.e_machine != EM_AARCH64 ||
#else
        true ||
#endif
        header.e_phentsize != sizeof(Elf64_Phdr) ||
        header.e_phnum > 1024)
    {
      diagnostic = "built executable is not a supported Linux host ELF file";
      return std::nullopt;
    }
    std::vector<Elf64_Phdr> loads;
    std::optional<Elf64_Phdr> dynamic;
    for (std::uint64_t i = 0; i < header.e_phnum; ++i)
    {
      Elf64_Phdr segment{};
      const auto offset = header.e_phoff + i * sizeof(Elf64_Phdr);
      if (offset < header.e_phoff || !read_at(input, fileSize, offset, segment))
      {
        diagnostic = "built executable has invalid ELF program headers";
        return std::nullopt;
      }
      if (segment.p_type == PT_LOAD) loads.push_back(segment);
      if (segment.p_type == PT_DYNAMIC) dynamic = segment;
    }
    ElfDynamicInfo result;
    if (!dynamic) return result;
    if (dynamic->p_filesz > 1024 * 1024 ||
        dynamic->p_offset > fileSize ||
        dynamic->p_filesz > fileSize - dynamic->p_offset)
    {
      diagnostic = "built executable has an invalid ELF dynamic segment";
      return std::nullopt;
    }
    std::uint64_t stringAddress = 0;
    std::uint64_t stringSize = 0;
    std::vector<std::uint64_t> neededOffsets;
    std::vector<std::uint64_t> searchOffsets;
    std::optional<std::uint64_t> sonameOffset;
    for (std::uint64_t i = 0; i < dynamic->p_filesz / sizeof(Elf64_Dyn); ++i)
    {
      Elf64_Dyn entry{};
      if (!read_at(input, fileSize,
                   dynamic->p_offset + i * sizeof(Elf64_Dyn), entry))
      {
        diagnostic = "built executable has unreadable ELF dynamic entries";
        return std::nullopt;
      }
      if (entry.d_tag == DT_NULL) break;
      if (entry.d_tag == DT_STRTAB) stringAddress = entry.d_un.d_ptr;
      if (entry.d_tag == DT_STRSZ) stringSize = entry.d_un.d_val;
      if (entry.d_tag == DT_NEEDED) neededOffsets.push_back(entry.d_un.d_val);
      if (entry.d_tag == DT_SONAME)
      {
        if (sonameOffset)
        {
          diagnostic = "built executable has multiple ELF SONAME entries";
          return std::nullopt;
        }
        sonameOffset = entry.d_un.d_val;
      }
      if (entry.d_tag == DT_RUNPATH || entry.d_tag == DT_RPATH)
        searchOffsets.push_back(entry.d_un.d_val);
    }
    if (stringAddress == 0 || stringSize == 0 || stringSize > 16 * 1024 * 1024)
    {
      diagnostic = "built executable has no usable ELF dynamic string table";
      return std::nullopt;
    }
    std::optional<std::uint64_t> tableOffset;
    for (const auto &load : loads)
      if (stringAddress >= load.p_vaddr &&
          stringAddress - load.p_vaddr < load.p_filesz)
      {
        const auto delta = stringAddress - load.p_vaddr;
        if (load.p_offset <= fileSize && delta <= fileSize - load.p_offset)
          tableOffset = load.p_offset + delta;
        break;
      }
    if (!tableOffset)
    {
      diagnostic = "built executable has an unmapped ELF dynamic string table";
      return std::nullopt;
    }
    for (const auto offset : neededOffsets)
    {
      std::string name;
      if (!read_string(input, fileSize, *tableOffset, stringSize, offset, name))
      {
        diagnostic = "built executable has an invalid ELF library name";
        return std::nullopt;
      }
      result.needed.push_back(std::move(name));
    }
    if (sonameOffset)
    {
      std::string name;
      if (!read_string(input, fileSize, *tableOffset, stringSize, *sonameOffset, name))
      {
        diagnostic = "built executable has an invalid ELF SONAME";
        return std::nullopt;
      }
      result.soname = std::move(name);
    }
    for (const auto offset : searchOffsets)
    {
      std::string path;
      if (!read_string(input, fileSize, *tableOffset, stringSize, offset, path))
      {
        diagnostic = "built executable has an invalid ELF runtime search path";
        return std::nullopt;
      }
      result.searchPaths.push_back(std::move(path));
    }
    return result;
#endif
  }
}
