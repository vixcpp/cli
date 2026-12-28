#include <vix/cli/commands/fmt/Formatting.hpp>
#include <vix/cli/project/ProjectDiscovery.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/cli/project/native/Validation.hpp>
#include <vix/engine/NativeSourceSelection.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/cli/project/cmake/CMakeFileApi.hpp>
#include <algorithm>
#include <array>
#include <fstream>
#include <set>
#include <stdexcept>
#include <system_error>

namespace vix::cli::formatting
{
  namespace
  {
    bool source(const fs::path &path)
    {
      const std::set<std::string> extensions{".c", ".cpp", ".cc",  ".cxx", ".hpp", ".hh",  ".hxx",
                                             ".h",   ".ipp", ".inl", ".ixx", ".cppm"};
      return extensions.contains(path.extension().string());
    }
    bool excluded(const fs::path &path)
    {
      static const std::set<std::string> names{
          ".git",         ".hg",          ".svn",      ".vix",      ".cache",      "build",
          "dist",         "out",          "generated", "vendor",    "third_party", "external",
          "dependencies", "node_modules", "_deps",     "CMakeFiles"};
      const auto name = path.filename().string();
      return names.contains(name) || name.starts_with("cmake-build-");
    }
    bool within(const fs::path &path, const fs::path &root)
    {
      const auto relative = path.lexically_relative(root);
      return !relative.empty() && !relative.is_absolute() && *relative.begin() != "..";
    }
    bool owned(const fs::path &path, const fs::path &root)
    {
      if (!within(path, root))
        return false;
      for (auto parent = path.parent_path(); parent != root; parent = parent.parent_path())
        if (parent.empty() || parent == parent.parent_path() || excluded(parent) ||
            fs::exists(parent / ".git") || fs::exists(parent / "CMakeCache.txt"))
          return false;
      return true;
    }
    void add_file(std::set<fs::path> &files, const fs::path &path)
    {
      files.insert(path);
      if (files.size() > 10000)
        throw std::runtime_error(
            "Formatting selection exceeds 10000 files; select a smaller directory");
    }
    void enumerate(const fs::path &root, std::set<fs::path> &files, bool headersOnly = false)
    {
      no_links(root);
      std::size_t visited = 0;
      for (fs::recursive_directory_iterator it(root), end; it != end; ++it)
      {
        if (++visited > 100000 || it.depth() > 64)
          throw std::runtime_error(
              "Formatting discovery limit exceeded; select a smaller directory");
        const auto path = it->path();
        no_links(path);
        if (it->is_symlink())
          throw std::runtime_error("Symbolic links are not supported in formatting selections: " +
                                   path.string());
        if (it->is_directory() &&
            (excluded(path) || fs::exists(path / ".git") || fs::exists(path / "CMakeCache.txt")))
        {
          it.disable_recursion_pending();
          continue;
        }
        if (it->is_regular_file() && source(path))
        {
          const auto ext = path.extension().string();
          if (!headersOnly || ext == ".h" || ext == ".hpp" || ext == ".hh" || ext == ".hxx" ||
              ext == ".ipp" || ext == ".inl")
            add_file(files, path);
        }
      }
    }
  } // namespace
  std::vector<fs::path> select(const fs::path &base, const fs::path &operand)
  {
    no_links(base);
    if (!fs::is_directory(base))
      throw std::runtime_error("--dir must name an existing directory");
    std::set<fs::path> files;
    if (!operand.empty())
    {
      no_links(base / operand);
      const auto path = fs::absolute(base / operand).lexically_normal();
      if (fs::is_directory(path))
        enumerate(path, files);
      else if (fs::is_regular_file(path) && source(path))
        add_file(files, path);
      else
        throw std::runtime_error("Select an existing C++ source, header or directory");
    }
    else
    {
      const auto location = project::discover_project(base);
      if (!location.success())
        throw std::runtime_error(
            "Cannot establish project ownership; select a file or directory explicitly");
      auto root = location.location->root;
      if (root.filename().empty() && root != root.root_path())
        root = root.parent_path();
      if (location.location->system == project::ProjectSystem::native_vix)
      {
        no_links(root / "vix.toml");
        if (fs::file_size(root / "vix.toml") > inputLimit)
          throw std::runtime_error("Manifest exceeds formatting discovery limit");
        const auto parsed = project::native::parse_native_manifest_file(root / "vix.toml");
        if (!parsed.valid() || !project::native::validate_native_project(*parsed.value).valid())
          throw std::runtime_error(
              "Invalid native manifest; cannot establish formatting ownership");
        vix::engine::native::NativeFeatureConfiguration configured;
        const vix::engine::native::NativeProject *project = &*parsed.value;
        if (vix::engine::native::has_native_feature_configuration(*project))
        {
          configured = vix::engine::native::configure_native_features(*project);
          if (!configured.valid()) throw std::runtime_error("Invalid native features; cannot establish formatting ownership");
          project = &*configured.project;
        }
        for (const auto &target : project->targets)
        {
          vix::engine::native::NativeSourceSelection conditional;
          const auto *sources = &target.sources;
          if (!target.sourceGroups.empty())
          {
            conditional = vix::engine::native::select_native_sources(
                target, vix::engine::native::native_host_source_platform());
            if (!conditional.valid())
              throw std::runtime_error("Cannot select native formatting sources: " + conditional.issues.front());
            sources = &conditional.sources;
          }
          for (const auto &name : *sources)
          {
            no_links(root / name);
            const auto path = (root / name).lexically_normal();
            if (!owned(path, root))
              continue;
            if (!fs::is_regular_file(path))
              throw std::runtime_error(
                  "Declared source is unavailable; select formatting inputs explicitly");
            if (source(path))
              add_file(files, path);
          }
          for (const auto &include : target.includes)
            for (const auto &name : include.paths)
            {
              no_links(root / name);
              const auto path = (root / name).lexically_normal();
              if (path == root || !owned(path / "owned.hpp", root))
                throw std::runtime_error("Broad or external include ownership is ambiguous; select "
                                         "formatting inputs explicitly");
              enumerate(path, files, true);
            }
        }
      }
      else
      {
        // Filesystem ownership includes new files that have not entered any
        // configured target yet. Existing File API replies can identify generated
        // sources, but formatting never configures a project to obtain them.
        enumerate(root, files);
        std::set<fs::path> generated;
        std::vector<fs::path> builds{root / "build"};
        const auto contexts = root / ".vix" / "build";
        if (fs::is_directory(contexts))
          for (const auto &entry : fs::directory_iterator(contexts))
          {
            if (builds.size() + 2 > 128)
              throw std::runtime_error(
                  "Too many build contexts; select formatting inputs explicitly");
            if (entry.is_directory())
            {
              builds.push_back(entry.path());
              builds.push_back(entry.path() / "backend");
            }
          }
        for (const auto &build : builds)
        {
          if (!fs::is_directory(build))
            continue;
          no_links(build);
          const auto reply = build / ".cmake" / "api" / "v1" / "reply";
          if (!fs::is_directory(reply))
            continue;
          no_links(reply);
          std::uintmax_t metadataBytes = 0;
          std::size_t metadataFiles = 0;
          auto latest = fs::file_time_type::min();
          for (const auto &entry : fs::directory_iterator(reply))
          {
            no_links(entry.path());
            if (!entry.is_regular_file())
              continue;
            if (++metadataFiles > 2048 || entry.file_size() > xmlLimit - metadataBytes)
              throw std::runtime_error(
                  "CMake metadata exceeds formatting discovery limits; select explicit inputs");
            metadataBytes += entry.file_size();
            if (entry.path().filename().string().starts_with("index-"))
              latest = std::max(latest, entry.last_write_time());
          }
          if (fs::last_write_time(root / "CMakeLists.txt") > latest)
            continue;
          const auto model = project::cmake::load_cmake_file_api_codemodel(build);
          if (!model.success() || model.codemodel->sourceRoot.lexically_normal() != root)
            continue;
          for (const auto &configuration : model.codemodel->configurations)
            for (const auto &target : configuration.targets)
            {
              if (target.imported || target.generatorProvided)
                continue;
              if (target.sourceDirectory.empty())
                throw std::runtime_error(
                    "CMake reply lacks source ownership; select explicit inputs");
              for (const auto &path : target.formattingSources)
                if (owned(path, root) && source(path))
                  add_file(files, path);
              for (const auto &path : target.generatedSources)
                generated.insert(path);
            }
        }
        for (const auto &path : generated)
          files.erase(path);
      }
    }
    if (files.size() > 10000)
      throw std::runtime_error(
          "Formatting selection exceeds 10000 files; select a smaller directory");
    return {files.begin(), files.end()};
  }
  std::string style(const fs::path &file)
  {
    bool configured = false;
    for (auto directory = file.parent_path(); !directory.empty();
         directory = directory.parent_path())
    {
      for (const auto &name : {".clang-format", "_clang-format"})
        if (fs::exists(directory / name))
        {
          no_links(directory / name);
          if (!fs::is_regular_file(directory / name) ||
              fs::file_size(directory / name) > inputLimit)
            throw std::runtime_error("Formatting configuration exceeds the supported file limit");
          configured = true;
        }
      if (directory == directory.root_path())
        break;
    }
    const std::string base = configured
                                 ? "BasedOnStyle: InheritParentConfig, "
                                 : "BasedOnStyle: LLVM, BreakBeforeBraces: Allman, IndentWidth: 2, "
                                   "NamespaceIndentation: All, ColumnLimit: 100, ";
    return "{" + base +
           "SortIncludes: Never, SortUsingDeclarations: Never, QualifierAlignment: Leave, "
           "InsertBraces: false, RemoveBracesLLVM: false, RemoveParentheses: Leave, "
           "RemoveSemicolon: false, IntegerLiteralSeparator: {Binary: 0, Decimal: 0, Hex: 0}, "
           "BreakStringLiterals: false, FixNamespaceComments: false, ReflowComments: false}";
  }
} // namespace vix::cli::formatting
