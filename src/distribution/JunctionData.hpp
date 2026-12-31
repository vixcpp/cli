#ifndef VIX_CLI_DISTRIBUTION_JUNCTION_DATA_HPP
#define VIX_CLI_DISTRIBUTION_JUNCTION_DATA_HPP

#include <vix/cli/distribution/Distribution.hpp>
#include <vix/engine/detail/WindowsReparseRecord.hpp>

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
    const auto decoded = vix::engine::detail::decode_windows_reparse_record(std::as_bytes(bytes));
    if (!decoded || decoded->tag != 0xa0000003u || decoded->relative ||
        !local_junction_target(decoded->printName) ||
        decoded->substituteName != u"\\??\\" + decoded->printName) return reject();
    // The installer accepts only its own canonical writer profile. Decoding
    // and lookup classification remain owned by the shared Engine primitive.
    const auto canonical = junction_data(decoded->printName);
    if (!canonical.valid() || canonical.value->size() != bytes.size() ||
        !std::equal(canonical.value->begin(), canonical.value->end(), bytes.begin())) return reject();
    auto target = decoded->printName;
    return {std::move(target), {}};
  }
}

#endif
