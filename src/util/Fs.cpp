/**
 *
 *  @file Fs.cpp
 *  @author Gaspard Kirira
 *
 *  Copyright 2025, Gaspard Kirira.  All rights reserved.
 *  https://github.com/vixcpp/vix
 *  Use of this source code is governed by a MIT license
 *  that can be found in the License file.
 *
 *  Vix.cpp
 */
#include <vix/cli/util/Fs.hpp>
#include <vix/env/Get.hpp>
#include <vix/env/GetOr.hpp>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <system_error>
#include <string_view>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace vix::cli::util
{
  namespace
  {
#ifndef _WIN32
    std::string default_executable_path()
    {
      const auto length = ::confstr(_CS_PATH, nullptr, 0);
      if (length == 0) return "/bin:/usr/bin";
      std::string value(length, '\0');
      if (::confstr(_CS_PATH, value.data(), length) == 0) return "/bin:/usr/bin";
      value.resize(length - 1);
      return value;
    }
#endif

    bool executable_candidate(const fs::path &path)
    {
      std::error_code ec;
      if (!fs::is_regular_file(path, ec) || ec) return false;
#ifdef _WIN32
      return true;
#else
      return ::access(path.c_str(), X_OK) == 0;
#endif
    }

    std::vector<fs::path> executable_candidates(const fs::path &name)
    {
#ifdef _WIN32
      if (name.has_extension()) return {name};
      std::vector<fs::path> names;
      const std::string extensions = vix::env::get_or("PATHEXT", ".COM;.EXE;.BAT;.CMD");
      std::size_t start = 0;
      while (start < extensions.size())
      {
        const auto end = extensions.find(';', start);
        const auto extension = extensions.substr(start, end == std::string::npos
            ? std::string::npos : end - start);
        if (!extension.empty()) names.emplace_back(name.string() + extension);
        if (end == std::string::npos) break;
        start = end + 1;
      }
#endif
#ifndef _WIN32
      std::vector<fs::path> names{name};
#endif
      return names;
    }
  }

  std::optional<fs::path> resolve_executable_on_path(const fs::path &name)
  {
    if (name.empty()) return std::nullopt;
    const auto names = executable_candidates(name);
    auto selected = [&](const fs::path &directory) -> std::optional<fs::path>
    {
      for (const auto &candidateName : names)
      {
        const auto candidate = directory / candidateName;
        if (!executable_candidate(candidate)) continue;
        std::error_code ec;
        const auto absolute = fs::absolute(candidate, ec);
        if (!ec) return absolute.lexically_normal();
      }
      return std::nullopt;
    };
    if (name.has_parent_path()) return selected({});

    const auto path = vix::env::get("PATH");
#ifdef _WIN32
    if (!path) return std::nullopt;
    constexpr char separator = ';';
#else
    // execvp uses the system default search path when PATH is absent. An
    // explicitly empty PATH entry selects the current directory.
    const std::string value = path ? path.value() : default_executable_path();
    constexpr char separator = ':';
#endif
    const std::string_view entries{
#ifdef _WIN32
        path.value()
#else
        value
#endif
    };
    std::size_t start = 0;
    while (start <= entries.size())
    {
      const auto end = entries.find(separator, start);
      const auto part = entries.substr(start, end == std::string_view::npos
          ? std::string_view::npos : end - start);
      if (auto found = selected(part.empty() ? fs::path{"."} : fs::path{part}))
        return found;
      if (end == std::string_view::npos) break;
      start = end + 1;
    }
    return std::nullopt;
  }

  bool file_exists(const fs::path &p)
  {
    std::error_code ec{};
    return fs::exists(p, ec) && !ec;
  }

  bool dir_exists(const fs::path &p)
  {
    std::error_code ec{};
    return fs::exists(p, ec) && fs::is_directory(p, ec) && !ec;
  }

  bool ensure_dir(const fs::path &p, std::string &err)
  {
    if (dir_exists(p))
      return true;

    std::error_code ec{};
    fs::create_directories(p, ec);
    if (ec)
    {
      err = ec.message();
      return false;
    }
    return true;
  }

  std::string read_text_file_or_empty(const fs::path &p)
  {
    std::ifstream ifs(p, std::ios::binary);
    if (!ifs)
      return {};

    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
  }

  bool write_text_file_atomic(const fs::path &p, const std::string &content)
  {
    std::error_code ec{};
    if (!p.parent_path().empty())
      fs::create_directories(p.parent_path(), ec);

    const fs::path tmp = p.string() + ".tmp";
    {
      std::ofstream ofs(tmp, std::ios::binary);
      if (!ofs)
        return false;

      ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
      ofs.flush();
      if (!ofs)
        return false;
    }

    fs::rename(tmp, p, ec);
    if (ec)
    {
      fs::remove(tmp, ec);
      return false;
    }
    return true;
  }

  std::optional<fs::path> find_project_root(fs::path start)
  {
    std::error_code ec{};
    start = fs::weakly_canonical(start, ec);
    if (ec)
      return std::nullopt;

    for (fs::path p = start; !p.empty(); p = p.parent_path())
    {
      if (file_exists(p / "CMakeLists.txt"))
        return p;

      if (p == p.root_path())
        break;
    }
    return std::nullopt;
  }

  void collect_files_recursive(
      const fs::path &root,
      const std::string &ext,
      std::vector<fs::path> &out)
  {
    std::error_code ec{};
    if (!dir_exists(root))
      return;

    for (auto it = fs::recursive_directory_iterator(root, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec))
    {
      if (ec)
        break;

      if (!it->is_regular_file(ec))
        continue;

      const fs::path p = it->path();
      if (ext.empty() || p.extension() == ext)
        out.push_back(p);
    }
  }

  void print_log_tail_fast(const fs::path &logPath, std::size_t maxLines)
  {
    std::ifstream ifs(logPath, std::ios::binary);
    if (!ifs)
      return;

    ifs.seekg(0, std::ios::end);
    const std::streamoff size = ifs.tellg();
    if (size <= 0)
      return;

    const std::streamoff chunkSize = 64 * 1024; // 64 KB
    std::string buffer;
    buffer.reserve(static_cast<std::size_t>(std::min<std::streamoff>(size, chunkSize)));

    std::streamoff pos = size;
    std::size_t linesFound = 0;
    std::string acc;

    while (pos > 0 && linesFound <= maxLines)
    {
      const std::streamoff readSize = std::min<std::streamoff>(chunkSize, pos);
      pos -= readSize;

      ifs.seekg(pos, std::ios::beg);
      buffer.assign(static_cast<std::size_t>(readSize), '\0');
      ifs.read(&buffer[0], readSize);
      if (!ifs)
        break;

      acc.insert(0, buffer);

      linesFound = 0;
      for (char c : acc)
        if (c == '\n')
          ++linesFound;

      if (linesFound > maxLines)
        break;
    }

    std::vector<std::string> lines;
    {
      std::istringstream is(acc);
      std::string line;
      while (std::getline(is, line))
        lines.push_back(line);
    }

    const std::size_t start = (lines.size() > maxLines) ? (lines.size() - maxLines) : 0;

    std::cerr << "\n--- " << logPath.string() << " (last "
              << (lines.size() - start) << " lines) ---\n";
    for (std::size_t i = start; i < lines.size(); ++i)
      std::cerr << lines[i] << "\n";
    std::cerr << "--- end ---\n\n";
  }

  bool executable_on_path(const std::string &exeName)
  {
    return resolve_executable_on_path(fs::path{exeName}).has_value();
  }

} // namespace vix::cli::util
