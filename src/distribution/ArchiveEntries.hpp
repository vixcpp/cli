#ifndef VIX_CLI_DISTRIBUTION_ARCHIVE_ENTRIES_HPP
#define VIX_CLI_DISTRIBUTION_ARCHIVE_ENTRIES_HPP

#include <vix/cli/distribution/Distribution.hpp>
#include <vix/cli/util/Utf8.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/engine/detail/PortableOutputComponent.hpp>

#include <deque>
#include <fstream>
#include <map>
#include <set>
#include <vector>

namespace vix::cli::distribution::detail
{
  // TAR and ZIP share this bounded filesystem admission policy. The caller
  // exclusively owns an empty staging directory; this is not a sandbox or an
  // installation transaction. No output is published by this helper.
  class ArchiveEntries
  {
    enum class Kind { directory, file, symlink };
    static constexpr std::size_t maximumNodes = 100000;
    static constexpr std::size_t maximumPathBytes = 4096;
    static constexpr std::size_t maximumNameBytes = 16 * 1024 * 1024;
    static constexpr std::uint64_t maximumFileBytes = 256ull * 1024 * 1024;
    static constexpr std::uint64_t maximumTotalBytes = 512ull * 1024 * 1024;
    using Path = std::filesystem::path;
    Path root_;
    std::optional<Error> error_;
    std::map<std::string, Kind> nodes_;
    std::map<std::string, std::string> spellings_;
    std::set<std::string> records_;
    std::map<std::string, std::string> links_;
    std::size_t nameBytes_{0};
    std::uint64_t fileBytes_{0};

    bool fail(std::string message, ErrorCode code = ErrorCode::unsafe_archive)
    {
      if (!error_) error_ = Error{code, std::move(message)};
      return false;
    }
    static Path path(std::string_view bytes)
    { return util::native_path_from_text(bytes); }
    static bool missing(const std::error_code &error)
    { return !error || error == std::errc::no_such_file_or_directory; }
    bool spelling(std::string_view name, bool linkTarget = false)
    {
      if (name.empty() || name.size() > maximumPathBytes || !util::valid_utf8(name) ||
          name.front() == '/' || name.find_first_of("\\:") != name.npos)
        return fail("archive path must be a bounded UTF-8 relative name");
      std::size_t depth = 0;
      for (std::size_t begin = 0; begin <= name.size();)
      {
        const auto slash = name.find('/', begin);
        const auto component = name.substr(begin, slash == name.npos ? name.size() - begin : slash - begin);
        if (++depth > 256) return fail("archive path exceeds its component budget");
        if (!linkTarget || (!component.empty() && component != "." && component != ".."))
        {
          if (component == "." || component == ".." || component.empty() ||
              vix::engine::native::detail::portable_output_component_issue(component))
            return fail("archive path contains an unsafe or nonportable component");
        }
        if (slash == name.npos) break;
        begin = slash + 1;
      }
      return true;
    }
    bool record(std::string_view name)
    {
      if (!valid() || !spelling(name)) return false;
      if (records_.size() == maximumNodes || !records_.insert(std::string{name}).second)
        return fail("archive contains duplicate paths or exceeds its entry budget");
      return true;
    }
    bool remember(const std::string &name, Kind kind)
    {
      if (nodes_.size() == maximumNodes || name.size() > maximumNameBytes - nameBytes_)
        return fail("archive tree exceeds its node or aggregate path-byte budget");
      auto folded = name;
      for (auto &byte : folded)
        if (byte >= 'A' && byte <= 'Z') byte = static_cast<char>(byte - 'A' + 'a');
      if (!spellings_.emplace(std::move(folded), name).second)
        return fail("archive contains case-colliding paths");
      nameBytes_ += name.size();
      return nodes_.emplace(name, kind).second || fail("archive entries have conflicting filesystem types");
    }
    bool directories(std::string_view name, bool includeLeaf)
    {
      for (std::size_t begin = 0; begin < name.size();)
      {
        const auto slash = name.find('/', begin);
        if (slash == name.npos && !includeLeaf) break;
        const std::string prefix{name.substr(0, slash == name.npos ? name.size() : slash)};
        const auto known = nodes_.find(prefix);
        std::error_code error;
        const auto status = std::filesystem::symlink_status(root_ / path(prefix), error);
        if (known != nodes_.end())
        {
          if (known->second != Kind::directory || error || !std::filesystem::is_directory(status) ||
              std::filesystem::is_symlink(status))
            return fail("archive entry traverses a symlink or a conflicting directory");
        }
        else
        {
          // An existing directory with an unknown logical spelling is an
          // alias/collision, including case and Unicode filesystem aliases.
          if (!missing(error) || std::filesystem::exists(status))
            return fail("archive directory collides with another path spelling");
          error.clear();
          if (!std::filesystem::create_directory(root_ / path(prefix), error) || error)
            return fail("archive directory could not be created", ErrorCode::staging_failed);
          if (!remember(prefix, Kind::directory)) return false;
        }
        if (slash == name.npos) break;
        begin = slash + 1;
      }
      return true;
    }
    bool absent(std::string_view name)
    {
      std::error_code error;
      const auto status = std::filesystem::symlink_status(root_ / path(name), error);
      return (missing(error) && !std::filesystem::exists(status)) ||
          fail("archive file collides with existing content or a filesystem alias");
    }
    std::optional<Kind> resolve_link(const std::string &name, const std::string &target)
    {
      std::deque<std::string> pending;
      const auto prepend = [&](std::string_view value)
      {
        std::size_t end = value.size();
        for (;;)
        {
          const auto slash = end == 0 ? value.npos : value.rfind('/', end - 1);
          const auto begin = slash == value.npos ? 0 : slash + 1;
          pending.emplace_front(value.substr(begin, end - begin));
          if (slash == value.npos) break;
          end = slash;
        }
      };
      std::vector<std::string> components;
      const auto parent = name.rfind('/');
      if (parent != name.npos)
      {
        std::size_t begin = 0;
        while (begin < parent)
        {
          const auto slash = name.find('/', begin);
          components.emplace_back(name.substr(begin, slash - begin));
          begin = slash + 1;
        }
      }
      prepend(target);
      unsigned expansions = 0;
      Kind kind = Kind::directory;
      while (!pending.empty())
      {
        auto component = std::move(pending.front()); pending.pop_front();
        if (component.empty() || component == ".") continue;
        if (component == "..")
        {
          if (components.empty()) { fail("archive symlink escapes the staging tree"); return {}; }
          components.pop_back(); kind = Kind::directory; continue;
        }
        components.push_back(std::move(component));
        if (components.size() > 256) { fail("archive symlink exceeds its component budget"); return {}; }
        std::string current;
        for (const auto &part : components) { if (!current.empty()) current += '/'; current += part; }
        const auto node = nodes_.find(current);
        if (node == nodes_.end()) { fail("archive symlink target is missing or has an inconsistent spelling"); return {}; }
        kind = node->second;
        if (kind == Kind::symlink)
        {
          if (++expansions > 40) { fail("archive symlink is cyclic or exceeds its link budget"); return {}; }
          components.pop_back(); prepend(links_.at(current)); kind = Kind::directory;
        }
        else if (!pending.empty() && kind != Kind::directory)
        { fail("archive symlink traverses a non-directory entry"); return {}; }
      }
      return kind;
    }
  public:
    explicit ArchiveEntries(const Path &staging)
    {
      std::error_code error;
      if (staging.empty()) { fail("archive staging directory is empty", ErrorCode::staging_failed); return; }
      std::filesystem::create_directories(staging, error);
      if (error) { fail("archive staging directory could not be created", ErrorCode::staging_failed); return; }
      const auto status = std::filesystem::symlink_status(staging, error);
      if (error || !std::filesystem::is_directory(status) || std::filesystem::is_symlink(status) ||
          !std::filesystem::is_empty(staging, error) || error)
      { fail("archive staging directory must be an empty real directory"); return; }
      root_ = std::filesystem::weakly_canonical(staging, error);
      if (error) fail("archive staging directory could not be resolved", ErrorCode::staging_failed);
    }
    [[nodiscard]] bool valid() const noexcept { return !error_; }
    [[nodiscard]] const std::optional<Error> &error() const noexcept { return error_; }
    [[nodiscard]] const Path &root() const noexcept { return root_; }
    bool directory(std::string_view name)
    { return record(name) && directories(name, true); }
    bool file(std::string_view name, std::string_view bytes, std::uint64_t mode)
    {
      if (!record(name) || !directories(name, false) || !absent(name)) return false;
      if (bytes.size() > maximumFileBytes || bytes.size() > maximumTotalBytes - fileBytes_)
        return fail("archive file payload exceeds its individual or aggregate byte budget");
      fileBytes_ += bytes.size();
      if (!remember(std::string{name}, Kind::file)) return false;
      std::ofstream output(root_ / path(name), std::ios::binary | std::ios::trunc);
      if (!output) return fail("archive file could not be created", ErrorCode::staging_failed);
      output.write(bytes.data(), static_cast<std::streamsize>(bytes.size())); output.close();
      if (!output) return fail("archive file could not be written", ErrorCode::staging_failed);
      auto permissions = std::filesystem::perms::owner_read | std::filesystem::perms::group_read | std::filesystem::perms::others_read;
      if ((mode & 0111u) != 0)
        permissions |= std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec | std::filesystem::perms::others_exec;
      std::error_code error;
      std::filesystem::permissions(root_ / path(name), permissions, std::filesystem::perm_options::replace, error);
      return !error || fail("archive file permissions could not be set", ErrorCode::staging_failed);
    }
    bool symlink(std::string_view name, std::string_view target)
    {
      if (!record(name) || !spelling(target, true) || !directories(name, false) || !absent(name)) return false;
      if (target.size() > maximumNameBytes - nameBytes_) return fail("archive symlink target budget exceeded");
      nameBytes_ += target.size();
      if (!remember(std::string{name}, Kind::symlink)) return false;
      links_.emplace(name, target);
      return true;
    }
    bool complete()
    {
      if (!valid()) return false;
      if (records_.empty()) return fail("archive is empty");
      std::map<std::string, Kind> targets;
      for (const auto &[name, target] : links_)
      {
        const auto kind = resolve_link(name, target);
        if (!kind) return false;
        targets.emplace(name, *kind);
      }
      for (const auto &[name, target] : links_)
      {
        if (!absent(name)) return false;
        std::error_code error;
        if (targets.at(name) == Kind::directory)
          std::filesystem::create_directory_symlink(path(target), root_ / path(name), error);
        else
          std::filesystem::create_symlink(path(target), root_ / path(name), error);
        if (error) return fail("archive symlink could not be created", ErrorCode::staging_failed);
      }
      return true;
    }
  };
}

#endif
