#ifndef VIX_CLI_DISTRIBUTION_ARCHIVE_ZIP_HPP
#define VIX_CLI_DISTRIBUTION_ARCHIVE_ZIP_HPP

#include "ArchiveEntries.hpp"

#include <algorithm>
#include <array>
#include <limits>
#include <zlib.h>

namespace vix::cli::distribution::detail
{
  // Release ZIP profile: single disk, stored/deflated entries, ASCII or
  // explicitly UTF-8 names, no encryption, descriptors, ZIP64 or special files.
  // This matches the existing seekable release writer; unsupported profiles
  // are rejected rather than interpreted as an authenticated partial archive.
  // https://pkware.cachefly.net/webdocs/casestudies/APPNOTE.TXT
  inline Result<std::filesystem::path> extract_zip(std::string_view bytes,
      const std::filesystem::path &staging)
  {
    const auto reject = [](std::string message, ErrorCode code = ErrorCode::unsafe_archive)
        -> Result<std::filesystem::path> { return {{}, Error{code, std::move(message)}}; };
    const auto u16 = [&](std::size_t offset) -> std::uint16_t
    {
      return static_cast<std::uint16_t>(static_cast<unsigned char>(bytes[offset]) |
          (static_cast<unsigned>(static_cast<unsigned char>(bytes[offset + 1])) << 8u));
    };
    const auto u32 = [&](std::size_t offset) -> std::uint32_t
    { return u16(offset) | (static_cast<std::uint32_t>(u16(offset + 2)) << 16u); };
    if (bytes.size() < 22) return reject("ZIP end record is missing or truncated");
    std::optional<std::size_t> end;
    const auto earliest = bytes.size() > 22 + 65535 ? bytes.size() - 22 - 65535 : 0;
    for (auto offset = bytes.size() - 22;; --offset)
    {
      if (u32(offset) == 0x06054b50u && u16(offset + 20) == bytes.size() - offset - 22)
      {
        if (end) return reject("ZIP contains ambiguous end records");
        end = offset;
      }
      if (offset == earliest) break;
    }
    if (!end) return reject("ZIP has no complete end record or contains trailing data");
    if (u16(*end + 4) != 0 || u16(*end + 6) != 0 || u16(*end + 8) != u16(*end + 10))
      return reject("multi-disk ZIP distribution archives are not supported", ErrorCode::unsupported_archive);
    const auto count = u16(*end + 10);
    const auto directorySize = static_cast<std::size_t>(u32(*end + 12));
    const auto directory = static_cast<std::size_t>(u32(*end + 16));
    if (count == 0xffffu || directorySize == 0xffffffffu || directory == 0xffffffffu)
      return reject("ZIP64 distribution archives are not supported", ErrorCode::unsupported_archive);
    if (count == 0 || directory > *end || directorySize != *end - directory)
      return reject("ZIP central directory is empty, truncated or inconsistent");

    const auto extras_valid = [&](std::size_t offset, std::size_t size)
    {
      const auto limit = offset + size;
      while (offset < limit)
      {
        if (limit - offset < 4) return false;
        const auto tag = u16(offset), length = u16(offset + 2);
        if (length > limit - offset - 4) return false;
        // Only metadata that cannot override paths, sizes or decoding is
        // admitted. The release writer currently emits no extra fields.
        if (tag != 0x5455u && tag != 0x000au && tag != 0x7875u) return false;
        offset += 4 + length;
      }
      return true;
    };
    struct Entry
    {
      std::string_view name;
      std::size_t local, payload, compressed, expanded;
      std::uint32_t crc, mode;
      std::uint16_t method;
      bool directory;
    };
    std::vector<Entry> entries;
    entries.reserve(count);
    std::size_t cursor = directory, nameBytes = 0;
    std::uint64_t expandedBytes = 0;
    for (unsigned index = 0; index < count; ++index)
    {
      if (*end - cursor < 46 || u32(cursor) != 0x02014b50u)
        return reject("ZIP central directory entry is truncated or malformed");
      const auto creator = u16(cursor + 4), version = u16(cursor + 6);
      const auto flags = u16(cursor + 8), method = u16(cursor + 10);
      const auto crc = u32(cursor + 16);
      const auto compressed = static_cast<std::size_t>(u32(cursor + 20));
      const auto expanded = static_cast<std::size_t>(u32(cursor + 24));
      const auto nameSize = u16(cursor + 28), extraSize = u16(cursor + 30), commentSize = u16(cursor + 32);
      const auto external = u32(cursor + 38);
      const auto local = static_cast<std::size_t>(u32(cursor + 42));
      if (version > 20 || (creator >> 8u) > 3 || ((creator >> 8u) != 0 && (creator >> 8u) != 3) ||
          (flags & ~0x0806u) != 0 || (method != 0 && method != 8) || (method == 0 && (flags & 6u) != 0) ||
          u16(cursor + 34) != 0 || compressed == 0xffffffffu || expanded == 0xffffffffu || local == 0xffffffffu)
        return reject("ZIP entry requires an unsupported encoding or extraction profile", ErrorCode::unsupported_archive);
      const auto variable = static_cast<std::size_t>(nameSize) + extraSize + commentSize;
      if (nameSize == 0 || nameSize > 4096 || variable > *end - cursor - 46 ||
          nameSize > 16u * 1024u * 1024u - nameBytes)
        return reject("ZIP entry names or metadata exceed the supported bounds");
      nameBytes += nameSize;
      const auto name = bytes.substr(cursor + 46, nameSize);
      if (((flags & 0x0800u) == 0 && std::any_of(name.begin(), name.end(),
              [](unsigned char ch) { return ch > 127; })) ||
          !extras_valid(cursor + 46 + nameSize, extraSize))
        return reject("ZIP names require ASCII or UTF-8 without overriding extra fields", ErrorCode::unsupported_archive);
      const bool isDirectory = name.back() == '/';
      const auto mode = (creator >> 8u) == 3 ? external >> 16u : 0u;
      const auto kind = mode & 0170000u;
      if ((kind != 0 && kind != 0100000u && kind != 0040000u) ||
          (kind == 0040000u && !isDirectory) || (kind == 0100000u && isDirectory) ||
          ((external & 0x10u) != 0 && !isDirectory) || (external & 0x08u) != 0)
        return reject("ZIP entry has a conflicting or unsupported filesystem type");
      if (expanded > 256u * 1024u * 1024u || expanded > 512ull * 1024ull * 1024ull - expandedBytes ||
          (isDirectory && expanded != 0) || (method == 0 && compressed != expanded))
        return reject("ZIP entry payload exceeds its bounds or has inconsistent sizes");
      expandedBytes += expanded;
      if (local > directory || directory - local < 30 || u32(local) != 0x04034b50u)
        return reject("ZIP local header is absent or overlaps its central directory");
      const auto localName = u16(local + 26), localExtra = u16(local + 28);
      const auto localVariable = static_cast<std::size_t>(localName) + localExtra;
      if (localVariable > directory - local - 30 || u16(local + 4) != version ||
          u16(local + 6) != flags || u16(local + 8) != method || u32(local + 14) != crc ||
          u32(local + 18) != compressed || u32(local + 22) != expanded ||
          bytes.substr(local + 30, localName) != name || !extras_valid(local + 30 + localName, localExtra))
        return reject("ZIP local and central entry identities disagree");
      const auto payload = local + 30 + localVariable;
      if (compressed > directory - payload)
        return reject("ZIP compressed payload is truncated or overlaps its directory");
      entries.push_back({name, local, payload, compressed, expanded, crc, mode, method, isDirectory});
      cursor += 46 + variable;
    }
    if (cursor != *end) return reject("ZIP directory contains unaccounted records");
    // Require an exact, nonoverlapping partition of local records. This also
    // rejects hidden/prefixed payloads, duplicated offsets and trailing gaps.
    auto ordered = entries;
    std::sort(ordered.begin(), ordered.end(), [](const auto &a, const auto &b) { return a.local < b.local; });
    std::size_t next = 0;
    for (const auto &entry : ordered)
    {
      if (entry.local != next) return reject("ZIP local records overlap or contain unaccounted bytes");
      next = entry.payload + entry.compressed;
    }
    if (next != directory) return reject("ZIP has unaccounted bytes before its central directory");

    ArchiveEntries outputs{staging};
    if (!outputs.valid()) return {{}, outputs.error()};
    std::array<char, 64 * 1024> buffer{};
    for (const auto &entry : entries)
    {
      auto payload = bytes.substr(entry.payload, entry.compressed);
      std::string expanded;
      if (entry.method == 8)
      {
        struct Inflation
        {
          z_stream stream{};
          bool initialized{false};
          ~Inflation() { if (initialized) inflateEnd(&stream); }
        } inflation;
        auto &stream = inflation.stream;
        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK)
          return reject("ZIP decompressor could not be initialized");
        inflation.initialized = true;
        stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(payload.data()));
        stream.avail_in = static_cast<uInt>(payload.size());
        for (;;)
        {
          stream.next_out = reinterpret_cast<Bytef *>(buffer.data());
          stream.avail_out = static_cast<uInt>(buffer.size());
          const auto before = stream.avail_in;
          const int status = inflate(&stream, Z_NO_FLUSH);
          const auto countBytes = buffer.size() - stream.avail_out;
          if (countBytes > entry.expanded - expanded.size())
            return reject("ZIP entry expands beyond its declared size");
          expanded.append(buffer.data(), countBytes);
          if (status == Z_STREAM_END)
          {
            if (stream.avail_in != 0) return reject("ZIP deflate payload contains trailing data");
            break;
          }
          if (status != Z_OK || (countBytes == 0 && stream.avail_in == before))
            return reject("ZIP deflate payload is malformed or truncated");
        }
        payload = expanded;
      }
      if (payload.size() != entry.expanded ||
          crc32(0, reinterpret_cast<const Bytef *>(payload.data()), static_cast<uInt>(payload.size())) != entry.crc)
        return reject("ZIP entry content failed its size or CRC check");
      const bool accepted = entry.directory ? outputs.directory(entry.name.substr(0, entry.name.size() - 1)) :
          outputs.file(entry.name, payload, entry.mode);
      if (!accepted) return {{}, outputs.error()};
    }
    if (!outputs.complete()) return {{}, outputs.error()};
    return {outputs.root(), {}};
  }
}

#endif
