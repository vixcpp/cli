#pragma once
#include <filesystem>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace vix::commands::new_cmd
{
  // Creation-only transaction: never replaces existing paths. No journal or project cache.
  class Creation
  {
  public:
    explicit Creation(const std::filesystem::path &root, bool createParents);
    ~Creation();
    Creation(const Creation &) = delete;
    Creation &operator=(const Creation &) = delete;
    void directory(std::string_view name);
    void write(std::string_view name, std::string_view bytes);
    bool exists(std::string_view name) const;
    bool empty() const;
    void finish();

  private:
    struct Entry
    {
      std::filesystem::path path;
      std::intptr_t handle{-1};
      std::intptr_t parent{-1};
      bool created{false};
      bool directory{false};
      std::string bytes;
    };
    std::vector<Entry> entries_;
    std::size_t root_{};
    bool complete_{false};
    void cleanup() noexcept;
    void open_directory(const std::filesystem::path &path, bool create);
  };
} // namespace vix::commands::new_cmd
