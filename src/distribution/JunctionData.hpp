#ifndef VIX_CLI_DISTRIBUTION_JUNCTION_DATA_HPP
#define VIX_CLI_DISTRIBUTION_JUNCTION_DATA_HPP

#include <vix/cli/distribution/Distribution.hpp>

#include <algorithm>
#include <span>

namespace vix::cli::distribution::detail
{
  // The bounded mount-point profile written by the managed installer. These
  // are native UTF-16 code units, never locale-converted narrow path strings.
  // https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ntifs/ns-ntifs-_reparse_data_buffer
  inline bool local_junction_target(std::u16string_view path)
  {
    return path.size() >= 3 && ((path[0] >= u'A' && path[0] <= u'Z') || (path[0] >= u'a' && path[0] <= u'z')) &&
        path[1] == u':' && path[2] == u'\\' && path.find(u'\0') == path.npos && path.find(u'/') == path.npos;
  }

  inline Result<std::vector<unsigned char>> junction_data(std::u16string_view path)
  {
    if (!local_junction_target(path) || path.size() > 4088)
      return {{}, Error{ErrorCode::unsupported_activation_platform,
          "managed Windows directory pointers require a bounded absolute local drive path"}};
    const std::u16string substitute = u"\\??\\" + std::u16string{path};
    const auto substituteBytes = substitute.size() * 2;
    const auto printBytes = path.size() * 2;
    const auto total = 16 + substituteBytes + 2 + printBytes + 2;
    if (total > 16 * 1024)
      return {{}, Error{ErrorCode::unsupported_activation_platform, "managed Windows directory pointer exceeds its native size bound"}};
    std::vector<unsigned char> bytes;
    bytes.reserve(total);
    const auto put = [&](std::uint32_t value, unsigned width)
    {
      for (unsigned index = 0; index < width; ++index)
        bytes.push_back(static_cast<unsigned char>((value >> (index * 8u)) & 0xffu));
    };
    put(0xa0000003u, 4); put(static_cast<std::uint32_t>(total - 8), 2); put(0, 2);
    put(0, 2); put(static_cast<std::uint32_t>(substituteBytes), 2);
    put(static_cast<std::uint32_t>(substituteBytes + 2), 2); put(static_cast<std::uint32_t>(printBytes), 2);
    for (const auto unit : substitute) put(unit, 2);
    put(0, 2);
    for (const auto unit : path) put(unit, 2);
    put(0, 2);
    return {std::move(bytes), {}};
  }

  inline Result<std::u16string> junction_target(std::span<const unsigned char> bytes)
  {
    const auto reject = []() -> Result<std::u16string>
    { return {{}, Error{ErrorCode::activation_failed, "managed Windows directory pointer has invalid or unsupported reparse data"}}; };
    if (bytes.size() < 24 || bytes.size() > 16 * 1024) return reject();
    const auto get16 = [&](std::size_t offset) -> std::uint16_t
    { return static_cast<std::uint16_t>(bytes[offset] | (static_cast<unsigned>(bytes[offset + 1]) << 8u)); };
    const auto tag = static_cast<std::uint32_t>(get16(0)) | (static_cast<std::uint32_t>(get16(2)) << 16u);
    const auto substituteBytes = static_cast<std::size_t>(get16(10));
    const auto printOffset = static_cast<std::size_t>(get16(12));
    const auto printBytes = static_cast<std::size_t>(get16(14));
    if (tag != 0xa0000003u || get16(4) != bytes.size() - 8 || get16(6) != 0 || get16(8) != 0 ||
        substituteBytes % 2 != 0 || printBytes % 2 != 0 || printOffset != substituteBytes + 2 ||
        16 + substituteBytes + 2 + printBytes + 2 != bytes.size() ||
        get16(16 + substituteBytes) != 0 || get16(bytes.size() - 2) != 0)
      return reject();
    std::u16string substitute, target;
    for (std::size_t offset = 0; offset < substituteBytes; offset += 2)
      substitute.push_back(static_cast<char16_t>(get16(16 + offset)));
    for (std::size_t offset = 0; offset < printBytes; offset += 2)
      target.push_back(static_cast<char16_t>(get16(16 + printOffset + offset)));
    if (!local_junction_target(target) || substitute != u"\\??\\" + target) return reject();
    return {std::move(target), {}};
  }
}

#endif
