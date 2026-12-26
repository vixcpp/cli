#ifndef VIX_CLI_BUILD_TOOL_IDENTITY_HPP
#define VIX_CLI_BUILD_TOOL_IDENTITY_HPP

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <vix/cli/util/Fs.hpp>
#include <vix/engine/Process.hpp>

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
    const auto selected = vix::cli::util::resolve_executable_on_path(fs::path{name});
    if (!selected) return "unresolved:" + std::string{name};
    std::error_code ec;
    const auto canonical = fs::canonical(*selected, ec);
    if (ec) return "unresolved:" + selected->string();
    const auto size = fs::file_size(canonical, ec);
    if (ec) return "unreadable:" + canonical.string();
    const auto modified = fs::last_write_time(canonical, ec);
    if (ec) return "unreadable:" + canonical.string();
    return selected->string() + "->" + canonical.string() + ':' +
        std::to_string(size) + ':' + vix::cli::util::file_time_ticks_decimal(modified);
  }

  // Ask a binary compiler driver where it will look for its linker. Do not
  // execute script wrappers during planning: their arguments may trigger
  // compilation side effects or a long-running build before cancellation is armed.
  inline std::string linker_file_identity(std::string_view compiler,
                                          std::string_view selection,
                                          const std::vector<std::string> &linkOptions = {})
  {
    if (compiler.empty()) return "unresolved-compiler-linker";
#ifdef _WIN32
    (void)linkOptions;
    return "compiler-selected:" + std::string{compiler} + ':' + std::string{selection};
#else
    const std::string linker = linker_executable_name(selection);
    const auto selectedCompiler = vix::cli::util::resolve_executable_on_path(
        std::filesystem::path{compiler});
    if (!selectedCompiler)
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    std::ifstream input(*selectedCompiler, std::ios::binary);
    char magic[2]{};
    if (input.read(magic, sizeof(magic)) && magic[0] == '#' && magic[1] == '!')
      return "compiler-script-linker:" + executable_file_identity(compiler) + ':' + linker;
    vix::engine::process::Command query;
    query.argv = {selectedCompiler->string()};
    for (std::size_t index = 0; index < linkOptions.size(); ++index)
    {
      const auto &option = linkOptions[index];
      if (option == "-B" && index + 1 < linkOptions.size())
      {
        query.argv.push_back(option);
        query.argv.push_back(linkOptions[++index]);
      }
      else if (option.starts_with("-B") && option.size() > 2)
        query.argv.push_back(option);
    }
    query.argv.push_back("-print-prog-name=" + linker);
    query.environment.emplace_back("LC_ALL", "C");
    query.mergeStdErr = false;
    const auto result = vix::engine::process::execute(query);
    if (!result.success())
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    std::string selected = result.output;
    const auto end = selected.find_first_of("\r\n");
    if (end != std::string::npos) selected.resize(end);
    if (selected.empty())
      return "unresolved-compiler-linker:" + std::string{compiler} + ':' + linker;
    return executable_file_identity(selected);
#endif
  }
}

#endif
