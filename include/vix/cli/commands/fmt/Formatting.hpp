#ifndef VIX_CLI_COMMANDS_FMT_FORMATTING_HPP
#define VIX_CLI_COMMANDS_FMT_FORMATTING_HPP
#include <filesystem>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
namespace vix::cli::formatting
{
  namespace fs = std::filesystem;
  inline constexpr std::size_t inputLimit = 1024 * 1024;
  inline constexpr std::size_t xmlLimit = 16 * 1024 * 1024;
  inline constexpr std::size_t outputLimit = 2 * 1024 * 1024;
  struct Snapshot
  {
    std::string bytes;
    fs::file_time_type modified;
    std::uintmax_t device{}, inode{}, links{}, mode{}, uid{}, gid{};
    std::int64_t changedSeconds{}, changedNanoseconds{};
  };
  void no_links(const fs::path &path);
  Snapshot snapshot(const fs::path &path);
  void verify(const fs::path &path, const Snapshot &before);
  void commit(const fs::path &path, const Snapshot &before, std::string_view bytes);
  std::vector<fs::path> select(const fs::path &base, const fs::path &operand);
  std::string style(const fs::path &file);
  std::vector<std::string_view> documents(std::string_view xml);
  std::string replacements(std::string_view xml, std::string_view original);
} // namespace vix::cli::formatting
#endif
