#ifndef VIX_CLI_NATIVE_MANIFEST_COMMENTS_HPP
#define VIX_CLI_NATIVE_MANIFEST_COMMENTS_HPP

#include <vix/engine/detail/ManifestReader.hpp>
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace vix::cli::project::native::manifest_comments
{
  // Frontend formatting only. Both documents use the shared TOML syntax
  // reader; this does not interpret build or package semantics. Comments follow
  // stable field/target/package anchors through canonical serialization. Inline
  // comments become preceding comment lines; removed-field comments survive at
  // the end. Source text is never evaluated or read from another file.
  constexpr std::size_t maximum_bytes = 16 * 1024 * 1024;
  constexpr std::size_t maximum_nodes = 262144;
  using Position = toml::source_position;
  inline std::uint64_t position(Position value)
  { return (static_cast<std::uint64_t>(value.line) << 32U) | value.column; }
  struct Region { Position begin, end; bool header{false}; };
  struct Anchor { std::string path; Position begin, end; };

  inline std::string child_path(const std::string &parent, std::string_view key)
  { return parent + "/key:" + std::to_string(key.size()) + ':' + std::string{key}; }

  inline std::string item_path(const std::string &parent, const toml::node &node, std::size_t index)
  {
    if (const auto *table = node.as_table())
    {
      for (const auto key : {"alias", "name"})
        if (const auto name = (*table)[key].value<std::string>())
          return parent + "/item:" + child_path(key, *name);
      if (const auto package = (*table)["package"].value<std::string>())
        if (const auto target = (*table)["target"].value<std::string>())
          return parent + "/item:" + child_path(*package, *target);
    }
    return parent + "/index:" + std::to_string(index);
  }

  struct Document
  {
    std::string_view text;
    toml::table root;
    std::map<std::uint64_t, std::size_t> points;
    std::vector<Region> protectedRegions;
    std::vector<Anchor> anchors;
    std::vector<std::size_t> lines{0};
    std::size_t nodes{0};

    explicit Document(std::string_view input) : text(input), root(toml::parse(input))
    {
      index_sources(root, 0);
      index_anchors(root, "root", true);
      auto next = points.begin();
      std::uint64_t line = 1, column = 1;
      // The shared reader removes the optional UTF-8 BOM before counting
      // one-based code-point columns. Tabs count as one, not a visual width.
      for (std::size_t byte = text.starts_with("\xEF\xBB\xBF") ? 3 : 0;;)
      {
        const auto here = (line << 32U) | column;
        if (next != points.end() && next->first < here)
          throw std::runtime_error("manifest source position is not a UTF-8 boundary");
        if (next != points.end() && next->first == here) { next->second = byte; ++next; }
        if (byte == text.size()) break;
        const auto first = static_cast<unsigned char>(text[byte]);
        const std::size_t count = first < 0x80U ? 1 : first < 0xE0U ? 2 : first < 0xF0U ? 3 : 4;
        if (count > text.size() - byte) throw std::runtime_error("incomplete manifest UTF-8 source position");
        if (first == '\n') { ++line; column = 1; lines.push_back(byte + 1); }
        else ++column;
        byte += count;
      }
      if (next != points.end()) throw std::runtime_error("manifest source position exceeds its document");
    }

    void remember(Position point)
    {
      if (!point) throw std::runtime_error("manifest source position is unavailable");
      points.emplace(position(point), 0);
    }
    void index_sources(const toml::node &node, unsigned depth)
    {
      if (++nodes > maximum_nodes || depth > 128)
        throw std::runtime_error("manifest comment projection exceeds its node/depth budget");
      // The reader's root region can end at a synthetic post-newline column.
      // It is not a token boundary and is not used by any comment anchor.
      if (depth) { remember(node.source().begin); remember(node.source().end); }
      if (node.is_string()) protectedRegions.push_back({node.source().begin, node.source().end});
      if (const auto *table = node.as_table())
      {
        if (depth && !table->is_inline())
          protectedRegions.push_back({node.source().begin, node.source().end, true});
        for (const auto &[key, value] : *table)
        {
          remember(key.source().begin); remember(key.source().end);
          protectedRegions.push_back({key.source().begin, key.source().end});
          index_sources(value, depth + 1);
        }
      }
      else if (const auto *array = node.as_array())
        for (const auto &value : *array) index_sources(value, depth + 1);
    }
    void index_anchors(const toml::table &table, const std::string &path, bool rootTable = false)
    {
      if (!rootTable) anchors.push_back({path + "/header", table.source().begin, table.source().end});
      for (const auto &[key, value] : table)
      {
        const auto nested = child_path(path, key.str());
        if (const auto *child = value.as_table(); child && !child->is_inline())
          index_anchors(*child, nested);
        else if (const auto *array = value.as_array(); array && array->is_array_of_tables() &&
                 std::all_of(array->begin(), array->end(), [](const auto &item) { return !item.as_table()->is_inline(); }))
        {
          std::map<std::string, std::size_t> occurrences;
          for (std::size_t i = 0; i < array->size(); ++i)
          {
            const auto item = item_path(nested, (*array)[i], i);
            const auto ordinal = occurrences[item]++;
            index_anchors(*(*array)[i].as_table(), item + "/occurrence:" + std::to_string(ordinal));
          }
        }
        else anchors.push_back({nested, key.source().begin, value.source().end});
      }
    }
    std::size_t offset(Position value) const { return points.at(position(value)); }
    std::size_t line_start(std::size_t offset) const
    { return *std::prev(std::upper_bound(lines.begin(), lines.end(), offset)); }
  };

  inline std::string preserve(std::string_view original, std::string canonical)
  {
    if (original.size() > maximum_bytes || canonical.size() > maximum_bytes)
      throw std::runtime_error("manifest comment projection exceeds its byte budget");
    if (original.find('#') == original.npos) return canonical;
    Document before(original), after(canonical);
    struct Bytes { std::size_t begin, end; };
    std::vector<Bytes> protectedBytes;
    for (const auto &region : before.protectedRegions)
    {
      const auto begin = before.offset(region.begin), end = before.offset(region.end);
      if (!region.header || (begin < original.size() && original[begin] == '['))
        protectedBytes.push_back({begin, end});
    }
    std::sort(protectedBytes.begin(), protectedBytes.end(), [](auto a, auto b) { return a.begin < b.begin; });
    std::vector<Bytes> merged;
    for (const auto &region : protectedBytes)
      if (!merged.empty() && region.begin <= merged.back().end) merged.back().end = (std::max)(merged.back().end, region.end);
      else merged.push_back(region);
    std::sort(before.anchors.begin(), before.anchors.end(), [](const auto &a, const auto &b) { return position(a.begin) < position(b.begin); });
    std::map<std::string, std::size_t> destinations;
    for (const auto &anchor : after.anchors)
      if (!destinations.emplace(anchor.path, after.line_start(after.offset(anchor.begin))).second)
        throw std::runtime_error("manifest comment anchor is ambiguous");
    std::map<std::size_t, std::vector<std::string>> insertions;
    std::size_t region = 0, additional = 0;
    for (std::size_t byte = 0; byte < original.size();)
    {
      while (region < merged.size() && merged[region].end <= byte) ++region;
      if (region < merged.size() && merged[region].begin <= byte) { byte = merged[region].end; continue; }
      if (original[byte] != '#') { ++byte; continue; }
      const auto newline = original.find('\n', byte);
      auto end = newline == original.npos ? original.size() : newline;
      if (end > byte && original[end - 1] == '\r') --end;
      const auto next = std::upper_bound(before.anchors.begin(), before.anchors.end(), byte,
          [&](std::size_t at, const Anchor &anchor) { return at < before.offset(anchor.begin); });
      const Anchor *anchor = next == before.anchors.end() ? nullptr : &*next;
      if (next != before.anchors.begin())
      {
        const auto &previous = *std::prev(next);
        if (byte < before.offset(previous.end) ||
            before.line_start(byte) == before.line_start(before.offset(previous.begin))) anchor = &previous;
      }
      const auto destination = anchor ? destinations.find(anchor->path) : destinations.end();
      const auto offset = destination == destinations.end() ? canonical.size() : destination->second;
      const auto comment = original.substr(byte, end - byte);
      if (comment.size() + 1 > maximum_bytes - canonical.size() - additional)
        throw std::runtime_error("retained manifest comments exceed their byte budget");
      additional += comment.size() + 1;
      insertions[offset].emplace_back(comment);
      byte = newline == original.npos ? original.size() : newline + 1;
    }
    std::string result;
    result.reserve(canonical.size() + additional + 1);
    std::size_t copied = 0;
    for (const auto &[offset, comments] : insertions)
    {
      result.append(canonical, copied, offset - copied);
      if (!result.empty() && result.back() != '\n') result.push_back('\n');
      for (const auto &comment : comments) { result += comment; result.push_back('\n'); }
      copied = offset;
    }
    result.append(canonical, copied);
    if (result.size() > maximum_bytes)
      throw std::runtime_error("retained manifest comments exceed their byte budget");
    if (toml::parse(result) != after.root)
      throw std::runtime_error("retaining manifest comments changed the candidate syntax tree");
    return result;
  }
}
#endif
