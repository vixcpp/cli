#ifndef VIX_CLI_BUILD_TOOL_IDENTITY_HPP
#define VIX_CLI_BUILD_TOOL_IDENTITY_HPP

#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>

namespace vix::cli::build
{
  inline std::string linker_executable_name(std::string_view selection)
  {
    if (selection == "mold") return "ld.mold";
    if (selection == "lld") return "ld.lld";
    if (selection == "bfd") return "ld.bfd";
    if (selection == "gold") return "ld.gold";
    return selection.empty() ? "ld" : std::string{selection};
  }

  inline std::string executable_file_identity(std::string_view name)
  {
    namespace fs = std::filesystem;
    if (name.empty()) return "missing tool name";
    fs::path executable{name};
    if (!executable.has_parent_path())
    {
      const char *path = std::getenv("PATH");
      const std::string entries = path ? path : "";
      std::size_t start = 0;
      bool found = false;
      while (start <= entries.size())
      {
#ifdef _WIN32
        const auto end = entries.find(';', start);
#else
        const auto end = entries.find(':', start);
#endif
        const auto directory = entries.substr(start, end == std::string::npos
            ? std::string::npos : end - start);
        std::error_code ec;
        const fs::path candidate = fs::path(directory) / executable;
        if (fs::is_regular_file(candidate, ec) && !ec)
        {
          executable = candidate;
          found = true;
          break;
        }
        if (end == std::string::npos) break;
        start = end + 1;
      }
      if (!found) return "unresolved:" + std::string{name};
    }
    std::error_code ec;
    const auto canonical = fs::weakly_canonical(executable, ec);
    if (ec) return "unresolved:" + executable.string();
    const auto size = fs::file_size(canonical, ec);
    if (ec) return "unreadable:" + canonical.string();
    const auto modified = fs::last_write_time(canonical, ec);
    if (ec) return "unreadable:" + canonical.string();
    return canonical.string() + ':' + std::to_string(size) + ':' +
        std::to_string(modified.time_since_epoch().count());
  }
}

#endif
