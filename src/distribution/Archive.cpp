#include <vix/cli/distribution/Runtime.hpp>
#include "ArchiveInput.hpp"
#include "ArchiveEntries.hpp"
#include "ArchiveZip.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <fstream>
#include <limits>
#include <zlib.h>

namespace vix::cli::distribution
{
  namespace fs = std::filesystem;
  namespace
  {
    Result<fs::path> path_error(ErrorCode code, std::string message)
    { return {{}, Error{code, std::move(message)}}; }

    using Pax = std::map<std::string, std::string>;
    std::optional<Pax> local_pax(std::string_view bytes)
    {
      if (bytes.empty() || bytes.size() > 64 * 1024) return {};
      Pax result;
      while (!bytes.empty())
      {
        const auto space = bytes.find(' ');
        if (space == bytes.npos || space == 0 || space > 6 || bytes.front() == '0') return {};
        std::size_t length = 0;
        const auto number = std::from_chars(bytes.data(), bytes.data() + space, length);
        if (number.ec != std::errc{} || number.ptr != bytes.data() + space || length > bytes.size() ||
            length < space + 4 || bytes[length - 1] != '\n') return {};
        const auto record = bytes.substr(space + 1, length - space - 2);
        const auto equals = record.find('=');
        if (equals == record.npos || equals == 0 || equals > 128 || record.find('\0') != record.npos) return {};
        const auto key = record.substr(0, equals), value = record.substr(equals + 1);
        // Local path/link overrides emitted by the release writer; ownership
        // and timestamps are metadata only and are never restored. Sparse,
        // binary-encoding and other content-altering extensions fail closed.
        if (key != "path" && key != "linkpath" && key != "size" && key != "mtime" && key != "atime" &&
            key != "ctime" && key != "uid" && key != "gid" && key != "uname" && key != "gname" &&
            key != "comment" && key != "charset" && key != "hdrcharset") return {};
        if ((key == "hdrcharset" && value != "ISO-IR 10646 2000 UTF-8") ||
            !result.emplace(key, value).second) return {};
        bytes.remove_prefix(length);
      }
      return result;
    }
  }

  Result<std::string> detail::read_archive_input(const fs::path &path,
      std::optional<std::uintmax_t> expectedSize)
  {
    std::error_code error;
    const auto size = fs::file_size(path, error);
    if (error || !fs::is_regular_file(path, error) || error)
      return {{}, Error{ErrorCode::artifact_fetch_failed, "downloaded distribution archive is not a readable regular file"}};
    if (size > maximum_distribution_archive_bytes ||
        size > static_cast<std::uintmax_t>(std::numeric_limits<std::streamsize>::max()) ||
        (expectedSize && size != *expectedSize))
      return {{}, Error{ErrorCode::artifact_digest_mismatch, "distribution archive size changed or exceeds the supported bound"}};
    std::ifstream input(path, std::ios::binary);
    if (!input)
      return {{}, Error{ErrorCode::artifact_fetch_failed, "downloaded distribution archive cannot be read"}};
    std::string bytes(static_cast<std::size_t>(size), '\0');
    if (size != 0)
      input.read(bytes.data(), static_cast<std::streamsize>(size));
    if (!input || input.peek() != std::char_traits<char>::eof() || input.bad())
      return {{}, Error{ErrorCode::artifact_digest_mismatch, "distribution archive changed while being read"}};
    return {std::move(bytes), {}};
  }

  Result<fs::path> SafeDistributionArchiveExtractor::extract(ArchiveFormat format, const fs::path &verifiedArchive,
                                               const fs::path &stagingDirectory)
  {
    const auto input = detail::read_archive_input(verifiedArchive);
    if (!input.valid())
      return {{}, input.error};
    return extract_verified_bytes(format, *input.value, stagingDirectory);
  }

  Result<fs::path> SafeDistributionArchiveExtractor::extract_verified_bytes(ArchiveFormat format,
      std::string_view verifiedBytes, const fs::path &stagingDirectory)
  try
  {
    if (verifiedBytes.empty() || verifiedBytes.size() > maximum_distribution_archive_bytes ||
        verifiedBytes.size() > std::numeric_limits<uInt>::max())
      return path_error(ErrorCode::unsafe_archive, "compressed release archive is empty or exceeds the supported bound");
    if (format == ArchiveFormat::zip)
      return detail::extract_zip(verifiedBytes, stagingDirectory);
    if (format != ArchiveFormat::tar_gz)
      return path_error(ErrorCode::unsupported_archive, "unsupported distribution archive format");
    struct Inflation
    {
      z_stream stream{};
      bool initialized{false};
      ~Inflation() { if (initialized) inflateEnd(&stream); }
    } inflation;
    auto &stream = inflation.stream;
    if (inflateInit2(&stream, MAX_WBITS + 16) != Z_OK)
      return path_error(ErrorCode::unsafe_archive, "release archive decompressor could not be initialized");
    inflation.initialized = true;
    // inflate reads its input; the legacy zlib ABI uses a mutable pointer.
    stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(verifiedBytes.data()));
    stream.avail_in = static_cast<uInt>(verifiedBytes.size());
    std::string tar;
    constexpr std::size_t maximumExpandedBytes = 512ull * 1024ull * 1024ull;
    std::array<char, 64 * 1024> buffer{};
    unsigned members = 0;
    for (;;)
    {
      stream.next_out = reinterpret_cast<Bytef *>(buffer.data());
      stream.avail_out = static_cast<uInt>(buffer.size());
      const auto before = stream.avail_in;
      const int status = inflate(&stream, Z_NO_FLUSH);
      const auto count = buffer.size() - stream.avail_out;
      if (tar.size() > maximumExpandedBytes || count > maximumExpandedBytes - tar.size())
        return path_error(ErrorCode::unsafe_archive, "expanded release archive exceeds the supported bound");
      tar.append(buffer.data(), count);
      if (status == Z_STREAM_END)
      {
        if (++members > 1024)
          return path_error(ErrorCode::unsafe_archive, "release archive contains too many gzip members");
        if (stream.avail_in == 0)
          break;
        // Concatenated gzip members are supported, but every member must have
        // valid framing and CRC. Unlike gzread, arbitrary trailing bytes or
        // transparent uncompressed input must never be accepted.
        auto *next = stream.next_in;
        const auto remaining = stream.avail_in;
        if (inflateReset2(&stream, MAX_WBITS + 16) != Z_OK)
          return path_error(ErrorCode::unsafe_archive, "release archive decompressor could not be reset");
        stream.next_in = next;
        stream.avail_in = remaining;
      }
      else if (status != Z_OK || (count == 0 && stream.avail_in == before))
        return path_error(ErrorCode::unsafe_archive, "tar.gz stream is malformed, truncated or failed integrity checks");
    }

    const auto octal = [](std::string_view field) -> std::optional<std::uint64_t>
    {
      std::size_t begin = 0;
      while (begin < field.size() && (field[begin] == ' ' || field[begin] == '\0'))
        ++begin;
      std::uint64_t result = 0;
      bool sawDigit = false;
      std::size_t i = begin;
      for (; i < field.size() && field[i] != '\0' && field[i] != ' '; ++i)
      {
        if (field[i] < '0' || field[i] > '7' || result > (UINT64_MAX - 7) / 8)
          return std::nullopt;
        result = result * 8 + static_cast<unsigned>(field[i] - '0');
        sawDigit = true;
      }
      for (; i < field.size(); ++i)
        if (field[i] != '\0' && field[i] != ' ') return std::nullopt;
      return sawDigit ? std::optional<std::uint64_t>{result} : std::optional<std::uint64_t>{0};
    };
    detail::ArchiveEntries outputs{stagingDirectory};
    if (!outputs.valid()) return {{}, outputs.error()};
    std::size_t offset = 0;
    std::size_t entries = 0;
    bool complete = false;
    std::optional<Pax> pendingPax;
    while (offset + 512 <= tar.size())
    {
      const auto *header = reinterpret_cast<const unsigned char *>(tar.data() + offset);
      bool allZero = true;
      for (std::size_t i = 0; i < 512; ++i)
        allZero = allZero && header[i] == 0;
      if (allZero)
      {
        const auto remaining = tar.size() - offset;
        if (remaining < 1024 || remaining % 512 != 0 ||
            !std::all_of(tar.begin() + static_cast<std::ptrdiff_t>(offset), tar.end(),
                [](char byte) { return byte == '\0'; }))
          return path_error(ErrorCode::unsafe_archive, "release archive has incomplete end records or trailing data");
        complete = true;
        break;
      }
      if (++entries > 100000)
        return path_error(ErrorCode::unsafe_archive, "release archive contains too many entries");
      const auto fieldText = [&](std::size_t start, std::size_t length)
      {
        const auto *begin = tar.data() + offset + start;
        const auto *end = static_cast<const char *>(std::memchr(begin, 0, length));
        return std::string{begin, end ? end : begin + length};
      };
      const auto checksum = octal(std::string_view{tar}.substr(offset + 148, 8));
      const auto size = octal(std::string_view{tar}.substr(offset + 124, 12));
      const auto mode = octal(std::string_view{tar}.substr(offset + 100, 8));
      if (!checksum || !size || !mode || *size > tar.size() || offset + 512 > tar.size() ||
          *size > static_cast<std::uint64_t>(tar.size() - offset - 512))
        return path_error(ErrorCode::unsafe_archive, "release archive header or entry size is invalid");
      std::uint64_t checksumSum = 0;
      for (std::size_t i = 0; i < 512; ++i)
        checksumSum += (i >= 148 && i < 156) ? static_cast<unsigned char>(' ') : header[i];
      if (checksumSum != *checksum)
        return path_error(ErrorCode::unsafe_archive, "release archive header checksum is invalid");
      std::string name = fieldText(0, 100);
      const std::string prefix = fieldText(345, 155);
      if (!prefix.empty())
        name = prefix + "/" + name;
      const char type = static_cast<char>(header[156]);
      const auto dataOffset = offset + 512;
      const auto padded = ((*size + 511) / 512) * 512;
      if (padded > tar.size() - offset - 512)
        return path_error(ErrorCode::unsafe_archive, "release archive entry is truncated");
      if (type == 'x')
      {
        if (pendingPax)
          return path_error(ErrorCode::unsafe_archive, "release archive contains consecutive local PAX overrides");
        pendingPax = local_pax(std::string_view{tar}.substr(dataOffset, static_cast<std::size_t>(*size)));
        if (!pendingPax)
          return path_error(ErrorCode::unsafe_archive, "release archive local PAX metadata is malformed or unsupported");
        offset += 512 + static_cast<std::size_t>(padded);
        continue;
      }
      std::string link = fieldText(157, 100);
      if (pendingPax)
      {
        if (const auto found = pendingPax->find("path"); found != pendingPax->end()) name = found->second;
        if (const auto found = pendingPax->find("linkpath"); found != pendingPax->end())
        {
          if (type != '2') return path_error(ErrorCode::unsafe_archive, "PAX link path has no symbolic link entry");
          link = found->second;
        }
        if (const auto found = pendingPax->find("size"); found != pendingPax->end())
        {
          std::uint64_t length = 0;
          const auto &value = found->second;
          const auto parsed = std::from_chars(value.data(), value.data() + value.size(), length);
          if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || length != *size)
            return path_error(ErrorCode::unsafe_archive, "PAX size is invalid or conflicts with the bounded entry header");
        }
        pendingPax.reset();
      }
      if (type == '5' && !name.empty() && name.back() == '/')
        name.pop_back();
      else if (!name.empty() && name.back() == '/')
        return path_error(ErrorCode::unsafe_archive, "non-directory archive entry has a directory path suffix");
      bool accepted = false;
      if (type == '\0' || type == '0')
        accepted = outputs.file(name, std::string_view{tar}.substr(dataOffset, static_cast<std::size_t>(*size)), *mode);
      else if (type == '5' || type == '2')
      {
        if (*size != 0)
          return path_error(ErrorCode::unsafe_archive, "non-file archive entry has a body");
        accepted = type == '5' ? outputs.directory(name) : outputs.symlink(name, link);
      }
      else
        return path_error(ErrorCode::unsafe_archive, "release archive contains a hardlink or special filesystem entry");
      if (!accepted) return {{}, outputs.error()};
      offset += 512 + static_cast<std::size_t>(padded);
    }
    if (entries == 0 || !complete || pendingPax)
      return path_error(ErrorCode::unsafe_archive, "release archive is empty, malformed or missing its end records");
    if (!outputs.complete()) return {{}, outputs.error()};
    return {outputs.root(), {}};
  }
  catch (const fs::filesystem_error &)
  {
    return path_error(ErrorCode::unsafe_archive, "archive contains a path that cannot be represented on this filesystem");
  }

} // namespace vix::cli::distribution
