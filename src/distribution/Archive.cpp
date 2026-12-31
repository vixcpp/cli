#include <vix/cli/distribution/Runtime.hpp>
#include "ArchiveInput.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <limits>
#include <set>
#include <zlib.h>

namespace vix::cli::distribution
{
  namespace fs = std::filesystem;
  namespace
  {
    Result<fs::path> path_error(ErrorCode code, std::string message)
    { return {{}, Error{code, std::move(message)}}; }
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

  Result<fs::path> SafeTarGzExtractor::extract(ArchiveFormat format, const fs::path &verifiedArchive,
                                               const fs::path &stagingDirectory)
  {
    if (format != ArchiveFormat::tar_gz)
      return path_error(ErrorCode::unsupported_archive, "only tar.gz distribution archives are supported safely");
    const auto input = detail::read_archive_input(verifiedArchive);
    if (!input.valid())
      return {{}, input.error};
    return extract_verified_bytes(format, *input.value, stagingDirectory);
  }

  Result<fs::path> SafeTarGzExtractor::extract_verified_bytes(ArchiveFormat format,
      std::string_view verifiedBytes, const fs::path &stagingDirectory)
  {
    if (format != ArchiveFormat::tar_gz)
      return path_error(ErrorCode::unsupported_archive, "only tar.gz distribution archives are supported safely");
    if (verifiedBytes.empty() || verifiedBytes.size() > maximum_distribution_archive_bytes ||
        verifiedBytes.size() > std::numeric_limits<uInt>::max())
      return path_error(ErrorCode::unsafe_archive, "compressed release archive is empty or exceeds the supported bound");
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
      for (std::size_t i = begin; i < field.size() && field[i] != '\0' && field[i] != ' '; ++i)
      {
        if (field[i] < '0' || field[i] > '7' || result > (UINT64_MAX - 7) / 8)
          return std::nullopt;
        result = result * 8 + static_cast<unsigned>(field[i] - '0');
        sawDigit = true;
      }
      return sawDigit ? std::optional<std::uint64_t>{result} : std::optional<std::uint64_t>{0};
    };
    const auto safeRelative = [](std::string_view text)
    {
      if (text.empty() || text.front() == '/' || text.find('\\') != std::string_view::npos ||
          text.find(':') != std::string_view::npos)
        return false;
      fs::path path{std::string{text}};
      if (path.is_absolute() || path.has_root_name() || path.has_root_directory())
        return false;
      for (const auto &part : path)
        if (part.empty() || part == "." || part == "..")
          return false;
      return true;
    };
    std::error_code ec;
    fs::create_directories(stagingDirectory, ec);
    if (ec)
      return path_error(ErrorCode::staging_failed, "archive staging directory is unavailable");
    if (fs::is_symlink(fs::symlink_status(stagingDirectory, ec)) || ec || !fs::is_empty(stagingDirectory, ec) || ec)
      return path_error(ErrorCode::unsafe_archive, "archive extraction destination must be an empty real directory");
    const auto root = fs::weakly_canonical(stagingDirectory, ec);
    if (ec)
      return path_error(ErrorCode::staging_failed, "archive staging root could not be canonicalized");
    std::set<std::string> seen;
    std::size_t offset = 0;
    std::size_t entries = 0;
    std::uint64_t totalFileBytes = 0;
    bool complete = false;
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
      if (type == '5' && !name.empty() && name.back() == '/')
        name.pop_back();
      else if (!name.empty() && name.back() == '/')
        return path_error(ErrorCode::unsafe_archive, "non-directory archive entry has a directory path suffix");
      if (!safeRelative(name))
        return path_error(ErrorCode::unsafe_archive, "release archive contains an unsafe relative path");
      const fs::path relative{name};
      const std::string key = relative.generic_string();
      if (!seen.insert(key).second)
        return path_error(ErrorCode::unsafe_archive, "release archive contains duplicate paths");
      const fs::path destination = root / relative;
      const auto normalized = destination.lexically_normal();
      const auto relativeToRoot = normalized.lexically_relative(root);
      if (relativeToRoot.empty() || relativeToRoot.is_absolute() || *relativeToRoot.begin() == "..")
        return path_error(ErrorCode::unsafe_archive, "release archive entry escapes staging");
      fs::path parent = destination.parent_path();
      for (auto cursor = parent; cursor != root && cursor.has_relative_path(); cursor = cursor.parent_path())
      {
        const auto status = fs::symlink_status(cursor, ec);
        if (!ec && fs::is_symlink(status))
          return path_error(ErrorCode::unsafe_archive, "release archive entry traverses a symlink");
        ec.clear();
      }
      const auto dataOffset = offset + 512;
      if (type == '\0' || type == '0')
      {
        if (*size > 256ull * 1024ull * 1024ull || totalFileBytes > maximumExpandedBytes - *size)
          return path_error(ErrorCode::unsafe_archive, "release archive file exceeds the supported bound");
        totalFileBytes += *size;
        fs::create_directories(parent, ec);
        if (ec)
          return path_error(ErrorCode::unsafe_archive, "release archive parent directory could not be created");
        std::ofstream output(destination, std::ios::binary | std::ios::trunc);
        if (!output)
          return path_error(ErrorCode::unsafe_archive, "release archive file could not be created");
        output.write(tar.data() + dataOffset, static_cast<std::streamsize>(*size));
        output.close();
        if (!output)
          return path_error(ErrorCode::unsafe_archive, "release archive file could not be written");
        auto permissions = fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read;
        if ((*mode & 0111u) != 0)
          permissions |= fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec;
        fs::permissions(destination, permissions, fs::perm_options::replace, ec);
        if (ec)
          return path_error(ErrorCode::unsafe_archive, "release archive file permissions could not be set");
      }
      else if (type == '5')
      {
        if (*size != 0)
          return path_error(ErrorCode::unsafe_archive, "directory archive entry has a body");
        fs::create_directories(destination, ec);
        if (ec)
          return path_error(ErrorCode::unsafe_archive, "release archive directory could not be created");
      }
      else if (type == '2')
      {
        const std::string target = fieldText(157, 100);
        const fs::path targetPath{target};
        if (*size != 0 || target.empty() || target.front() == '/' ||
            target.find('\\') != std::string::npos || target.find(':') != std::string::npos ||
            targetPath.is_absolute() || targetPath.has_root_name() || targetPath.has_root_directory())
          return path_error(ErrorCode::unsafe_archive, "release archive symlink is unsafe");
        const auto resolved = (relative.parent_path() / targetPath).lexically_normal();
        const auto linkRelative = resolved.lexically_relative(fs::path{"."});
        if (linkRelative.empty() || linkRelative.is_absolute() || *linkRelative.begin() == "..")
          return path_error(ErrorCode::unsafe_archive, "release archive symlink escapes staging");
        fs::create_directories(parent, ec);
        if (ec)
          return path_error(ErrorCode::unsafe_archive, "release archive symlink parent could not be created");
        fs::create_symlink(target, destination, ec);
        if (ec)
          return path_error(ErrorCode::unsafe_archive, "release archive symlink could not be created");
      }
      else
        return path_error(ErrorCode::unsafe_archive, "release archive contains a hardlink or special filesystem entry");
      const auto padded = ((*size + 511) / 512) * 512;
      if (padded > tar.size() - offset - 512)
        return path_error(ErrorCode::unsafe_archive, "release archive entry is truncated");
      offset += 512 + static_cast<std::size_t>(padded);
    }
    if (entries == 0 || !complete)
      return path_error(ErrorCode::unsafe_archive, "release archive is empty, malformed or missing its end records");
    return {root, {}};
  }

} // namespace vix::cli::distribution
