#ifndef VIX_CLI_TESTS_DISTRIBUTION_TEST_DIRECTORY_HPP
#define VIX_CLI_TESTS_DISTRIBUTION_TEST_DIRECTORY_HPP

#include <filesystem>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>

namespace vix::cli::tests
{
  class DistributionTestDirectory
  {
  public:
    std::filesystem::path root;
    explicit DistributionTestDirectory(std::string_view label = "archive")
    {
      if (label.empty() || label.size() > 96 || label.find_first_of("/\\:") != label.npos)
        throw std::runtime_error("invalid distribution fixture label");
      std::random_device random;
      for (unsigned attempt = 0; attempt != 128; ++attempt)
      {
        const auto candidate = std::filesystem::temp_directory_path() /
            ("vix-distribution-" + std::string{label} + "-" + std::to_string(random()));
        if (std::filesystem::create_directory(candidate))
        {
          root = candidate;
          return;
        }
      }
      throw std::runtime_error("cannot claim isolated distribution fixture");
    }
    ~DistributionTestDirectory()
    {
      std::error_code ignored;
      const auto status = std::filesystem::symlink_status(root, ignored);
      if (ignored)
        return;
      if (!std::filesystem::is_directory(status) || std::filesystem::is_symlink(status))
      {
        std::filesystem::remove(root, ignored);
        return;
      }
      for (std::filesystem::recursive_directory_iterator entry(root, ignored), end;
           entry != end && !ignored; entry.increment(ignored))
        if (std::filesystem::is_regular_file(entry->symlink_status(ignored)))
          std::filesystem::permissions(entry->path(), std::filesystem::perms::owner_write,
              std::filesystem::perm_options::add, ignored);
      std::filesystem::remove_all(root, ignored);
    }
    DistributionTestDirectory(const DistributionTestDirectory &) = delete;
    DistributionTestDirectory &operator=(const DistributionTestDirectory &) = delete;
  };
}

#endif
