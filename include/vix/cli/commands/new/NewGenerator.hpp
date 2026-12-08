#pragma once

#include <filesystem>
#include <string>

namespace vix::commands::new_cmd::generator
{
  namespace fs = std::filesystem;

  bool initialize_native_project(const fs::path &root, std::string &diagnostic);

  bool generate_native_project(const fs::path &projectDir, const std::string &projectName,
                               std::string &diagnostic);
} // namespace vix::commands::new_cmd::generator
