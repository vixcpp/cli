#ifndef VIX_CLI_DISTRIBUTION_ARCHIVE_INPUT_HPP
#define VIX_CLI_DISTRIBUTION_ARCHIVE_INPUT_HPP

#include <vix/cli/distribution/Distribution.hpp>

namespace vix::cli::distribution::detail
{
  // Read a fixed observed size, bounded before allocation. File growth or
  // truncation cannot turn an iterator read into an unbounded allocation.
  [[nodiscard]] Result<std::string> read_archive_input(
      const std::filesystem::path &path, std::optional<std::uintmax_t> expectedSize = {});
}

#endif
