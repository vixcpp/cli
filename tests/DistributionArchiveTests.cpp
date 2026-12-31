#include <vix/cli/distribution/Runtime.hpp>
#include <vix/cli/util/Utf8.hpp>
#include <vix/cli/util/NativePathText.hpp>
#include <vix/engine/detail/PortableOutputComponent.hpp>
#include "../src/distribution/ArchiveInput.hpp"
#include "DistributionTestDirectory.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>
#include <zlib.h>

namespace fs = std::filesystem;
namespace d = vix::cli::distribution;
namespace
{
  void require(bool condition, const char *message)
  {
    if (!condition)
      throw std::runtime_error(message);
  }
  using Fixture = vix::cli::tests::DistributionTestDirectory;
  std::string tar_file(std::string_view name, std::string_view body, char type = '0', std::string_view link = {})
  {
    std::array<char, 512> header{};
    require(name.size() < 100 && body.size() < 65536 && link.size() < 100, "invalid fixture record");
    std::copy(name.begin(), name.end(), header.begin());
    std::copy_n("0000755", 7, header.begin() + 100);
    require(std::snprintf(header.data() + 124, 12, "%011o", static_cast<unsigned>(body.size())) == 11,
        "cannot encode fixture size");
    std::fill(header.begin() + 148, header.begin() + 156, ' ');
    header[156] = type;
    std::copy(link.begin(), link.end(), header.begin() + 157);
    std::copy_n("ustar\0", 6, header.begin() + 257);
    unsigned checksum = 0;
    for (const auto byte : header)
      checksum += static_cast<unsigned char>(byte);
    require(std::snprintf(header.data() + 148, 7, "%06o", checksum) == 6, "cannot encode fixture checksum");
    header[154] = '\0';
    header[155] = ' ';
    std::string result(header.begin(), header.end());
    result.append(body);
    result.resize(512 + ((body.size() + 511) / 512) * 512, '\0');
    return result;
  }
  void gzip(const fs::path &path, const std::string &bytes)
  {
#ifdef _WIN32
    gzFile output = gzopen_w(path.c_str(), "wb");
#else
    gzFile output = gzopen(path.c_str(), "wb");
#endif
    require(output != nullptr, "cannot create fixture archive");
    const int amount = gzwrite(output, bytes.data(), static_cast<unsigned>(bytes.size()));
    const int closed = gzclose(output);
    require(amount == static_cast<int>(bytes.size()) && closed == Z_OK, "cannot write fixture archive");
  }
  std::string read(const fs::path &path)
  {
    std::ifstream input(path, std::ios::binary);
    require(input.good(), "cannot read fixture archive");
    return {std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
  }
  void little_endian(std::string &output, std::uint32_t value, unsigned width)
  {
    for (unsigned index = 0; index < width; ++index)
      output.push_back(static_cast<char>((value >> (8u * index)) & 0xffu));
  }
  void replace_le(std::string &bytes, std::size_t offset, std::uint32_t value, unsigned width)
  {
    std::string replacement;
    little_endian(replacement, value, width);
    bytes.replace(offset, width, replacement);
  }
  struct ZipEntry
  {
    std::string name, body;
    std::uint16_t method{0}, flags{0};
    std::uint32_t mode{0100755};
  };
  std::string zip(const std::vector<ZipEntry> &entries)
  {
    std::string locals, central;
    for (const auto &entry : entries)
    {
      auto payload = entry.body;
      if (entry.method == 8)
      {
        z_stream stream{};
        require(deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK,
            "cannot initialize fixture deflate stream");
        payload.resize(compressBound(static_cast<uLong>(entry.body.size())) + 64);
        stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(entry.body.data()));
        stream.avail_in = static_cast<uInt>(entry.body.size());
        stream.next_out = reinterpret_cast<Bytef *>(payload.data());
        stream.avail_out = static_cast<uInt>(payload.size());
        const auto status = deflate(&stream, Z_FINISH);
        const auto size = stream.total_out;
        const auto closed = deflateEnd(&stream);
        require(status == Z_STREAM_END && closed == Z_OK, "cannot encode fixture deflate stream");
        payload.resize(size);
      }
      const auto crc = static_cast<std::uint32_t>(crc32(0, reinterpret_cast<const Bytef *>(entry.body.data()),
          static_cast<uInt>(entry.body.size())));
      const auto localOffset = static_cast<std::uint32_t>(locals.size());
      std::string identity;
      little_endian(identity, 20, 2); little_endian(identity, entry.flags, 2); little_endian(identity, entry.method, 2);
      little_endian(identity, 0, 4); little_endian(identity, crc, 4);
      little_endian(identity, static_cast<std::uint32_t>(payload.size()), 4);
      little_endian(identity, static_cast<std::uint32_t>(entry.body.size()), 4);
      little_endian(identity, static_cast<std::uint32_t>(entry.name.size()), 2); little_endian(identity, 0, 2);
      little_endian(locals, 0x04034b50u, 4); locals += identity; locals += entry.name; locals += payload;
      little_endian(central, 0x02014b50u, 4); little_endian(central, (3u << 8u) | 20u, 2);
      central += identity;
      little_endian(central, 0, 2); little_endian(central, 0, 2); little_endian(central, 0, 2);
      little_endian(central, entry.mode << 16u, 4); little_endian(central, localOffset, 4); central += entry.name;
    }
    std::string result = locals + central;
    little_endian(result, 0x06054b50u, 4); little_endian(result, 0, 2); little_endian(result, 0, 2);
    little_endian(result, static_cast<std::uint32_t>(entries.size()), 2);
    little_endian(result, static_cast<std::uint32_t>(entries.size()), 2);
    little_endian(result, static_cast<std::uint32_t>(central.size()), 4);
    little_endian(result, static_cast<std::uint32_t>(locals.size()), 4); little_endian(result, 0, 2);
    return result;
  }
}

static int archive_main(int argc, char **argv)
try
{
  if (argc == 5 && std::string_view{argv[1]} == "--extract")
  {
    const std::string_view format{argv[2]};
    require(format == "zip" || format == "tar.gz", "invalid fixture archive format");
    d::SafeDistributionArchiveExtractor extractor;
    const auto result = extractor.extract(format == "zip" ? d::ArchiveFormat::zip : d::ArchiveFormat::tar_gz,
        vix::cli::util::native_path_from_text(argv[3]), vix::cli::util::native_path_from_text(argv[4]));
    if (!result.valid()) throw std::runtime_error(result.error->message);
    return 0;
  }
  require(argc == 1, "invalid archive test arguments");
  for (const auto *name : {"CONIN$", "conout$", "COM\xc2\xb9.hpp", "Lpt\xc2\xb2.cpp", "trailing.", "drive:name"})
    require(vix::engine::native::detail::portable_output_component_issue(name).has_value(),
        "reserved or nonportable output component was accepted");
  for (const auto *name : {"library.hpp", "directory with spaces", "\xc3\xa9.hpp"})
    require(!vix::engine::native::detail::portable_output_component_issue(name),
        "ordinary Unicode or spaced output component was rejected");
  for (const auto *text : {"", "ASCII", "\xc3\xa9", "\xf0\x9f\x8c\x8d"})
    require(vix::cli::util::valid_utf8(text), "valid UTF-8 was rejected");
  for (const auto *text : {"\xc0\x80", "\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xe2\x82"})
    require(!vix::cli::util::valid_utf8(text), "malformed UTF-8 was accepted");
  Fixture fixture;
  const auto record = tar_file("bin/vix", "complete binary");
  d::SafeTarGzExtractor extractor;
  const auto check = [&](const char *name, const std::string &tar, bool valid)
  {
    const auto archive = fixture.root / (std::string{name} + ".tar.gz");
    gzip(archive, tar);
    const auto result = extractor.extract(d::ArchiveFormat::tar_gz, archive, fixture.root / name);
    if (result.valid() != valid)
      throw std::runtime_error(std::string{name} + ": " + (result.error ? result.error->message : "incomplete archive accepted"));
    if (!valid)
      require(result.error && result.error->code == d::ErrorCode::unsafe_archive, "wrong archive error category");
  };
  check("complete", record + std::string(1024, '\0'), true);
  check("record-padding", record + std::string(2048, '\0'), true);
  check("missing-end-records", record, false);
  check("one-end-record", record + std::string(512, '\0'), false);
  check("trailing-data", record + std::string(1024, '\0') + "unexpected", false);
  check("nonzero-trailing-record", record + std::string(1024, '\0') + record, false);
  check("truncated-record", record.substr(0, 520), false);
  check("partial-end-record", record + std::string(1023, '\0'), false);
  auto checksum = record;
  checksum[0] ^= 1;
  check("checksum", checksum + std::string(1024, '\0'), false);
  const auto complete_tar = [](std::string records) { return records + std::string(1024, '\0'); };
  check("unicode-member", complete_tar(tar_file("include/\xc3\xa9 header.hpp", "original bytes")), true);
  require(read(fixture.root / "unicode-member" / fs::path{u8"include/\u00e9 header.hpp"}) == "original bytes",
      "Unicode member spelling or original content was changed");
  unsigned unsafePath = 0;
  for (const auto *name : {"../escape", "/absolute", "C:/drive", "a\\b", "dir/../escape", "./dot", "a//b",
      "NUL.hpp", "CONIN$", "LPT\xc2\xb9.txt", "space ", "dot.", "stream:content", "bad\x01name", "bad\xffname"})
  {
    const auto caseName = std::string{"unsafe-path-"} + std::to_string(unsafePath++);
    check(caseName.c_str(), complete_tar(tar_file(name, "unsafe")), false);
  }
  check("duplicate-path", complete_tar(tar_file("bin/a", "first") + tar_file("bin/a", "second")), false);
  check("case-collision", complete_tar(tar_file("Bin/a", "first") + tar_file("bin/b", "second")), false);
  check("file-directory-collision", complete_tar(tar_file("bin", "first") + tar_file("bin/a", "second")), false);
  check("directory-file-collision", complete_tar(tar_file("bin/a", "first") + tar_file("bin", "second")), false);
  check("hardlink", complete_tar(tar_file("link", {}, '1', "target")), false);
  check("special-file", complete_tar(tar_file("fifo", {}, '6')), false);
  check("link-escape", complete_tar(tar_file("link", {}, '2', "../outside")), false);
  check("link-cycle", complete_tar(tar_file("a", {}, '2', "b") + tar_file("b", {}, '2', "a")), false);
  check("link-missing", complete_tar(tar_file("link", {}, '2', "missing")), false);
  check("link-parent", complete_tar(tar_file("a", {}, '2', "target") + tar_file("a/file", "unsafe")), false);
  check("link-resolved-parent-escape", complete_tar(tar_file("dir/file", "content") +
      tar_file("dir/up", {}, '2', "..") + tar_file("escape", {}, '2', "dir/up/../outside")), false);
  const auto pax_record = [](std::string_view key, std::string_view value)
  {
    const auto body = " " + std::string{key} + "=" + std::string{value} + "\n";
    auto length = body.size() + 1;
    while (std::to_string(length).size() + body.size() != length)
      length = std::to_string(length).size() + body.size();
    return std::to_string(length) + body;
  };
  check("pax-unicode", complete_tar(tar_file("PaxHeader", pax_record("path", "include/\xc3\xa9.hpp"), 'x') +
      tar_file("fallback", "PAX bytes")), true);
  require(read(fixture.root / "pax-unicode" / fs::path{u8"include/\u00e9.hpp"}) == "PAX bytes",
      "PAX path override was not applied");
  check("pax-traversal", complete_tar(tar_file("PaxHeader", pax_record("path", "../outside"), 'x') +
      tar_file("fallback", "bytes")), false);
  check("pax-orphan", complete_tar(tar_file("PaxHeader", pax_record("path", "include/api.hpp"), 'x')), false);
  check("pax-duplicate", complete_tar(tar_file("PaxHeader", pax_record("path", "one") + pax_record("path", "two"), 'x') +
      tar_file("fallback", "bytes")), false);
  check("pax-malformed", complete_tar(tar_file("PaxHeader", "999 path=unavailable\n", 'x') + tar_file("fallback", "bytes")), false);
  check("pax-unknown", complete_tar(tar_file("PaxHeader", pax_record("GNU.sparse.map", "0,512"), 'x') +
      tar_file("fallback", "bytes")), false);
  check("pax-size-conflict", complete_tar(tar_file("PaxHeader", pax_record("size", "900"), 'x') +
      tar_file("fallback", "bytes")), false);
  check("pax-binary", complete_tar(tar_file("PaxHeader", pax_record("hdrcharset", "BINARY"), 'x') +
      tar_file("fallback", "bytes")), false);
#if !defined(_WIN32)
  check("forward-link", complete_tar(tar_file("bin/alias", {}, '2', "vix") + tar_file("bin/vix", "linked")), true);
  require(read(fixture.root / "forward-link/bin/alias") == "linked", "forward symlink did not resolve within the tree");
  check("directory-link", complete_tar(tar_file("include/api.hpp", "header") + tar_file("headers", {}, '2', "include")), true);
  require(read(fixture.root / "directory-link/headers/api.hpp") == "header", "directory symlink did not resolve within the tree");
#endif
  const auto unicode = fixture.root / fs::path{u8"archive \u00e9.tar.gz"};
  gzip(unicode, record + std::string(1024, '\0'));
  require(extractor.extract(d::ArchiveFormat::tar_gz, unicode, fixture.root / "unicode-output").valid(),
      "native Unicode archive path could not be opened");
  const auto bytes = read(unicode);
  const auto byte_case = [&](const char *name, std::string_view input, bool valid)
  {
    const auto result = extractor.extract_verified_bytes(d::ArchiveFormat::tar_gz, input, fixture.root / name);
    if (result.valid() != valid)
      throw std::runtime_error(std::string{name} + ": " + (result.error ? result.error->message : "invalid gzip accepted"));
    if (!valid)
      require(result.error && result.error->code == d::ErrorCode::unsafe_archive, "wrong gzip error category");
  };
  byte_case("plain-tar", record + std::string(1024, '\0'), false);
  byte_case("gzip-trailing-junk", bytes + "untrusted", false);
  byte_case("gzip-truncated", std::string_view{bytes}.substr(0, bytes.size() - 1), false);
  auto corrupt = bytes;
  corrupt[corrupt.size() - 8] ^= 1;
  byte_case("gzip-crc", corrupt, false);
  byte_case("empty-gzip-input", {}, false);
  const auto first = fixture.root / "first.gz", second = fixture.root / "second.gz";
  gzip(first, record.substr(0, 512));
  gzip(second, record.substr(512) + std::string(1024, '\0'));
  byte_case("gzip-concatenated", read(first) + read(second), true);
  gzip(first, {});
  const auto emptyMember = read(first);
  auto members = bytes;
  for (unsigned index = 0; index != 1023; ++index)
    members += emptyMember;
  byte_case("gzip-member-boundary", members, true);
  byte_case("gzip-member-limit", members + emptyMember, false);

  const auto bounded = d::detail::read_archive_input(unicode, bytes.size());
  require(bounded.valid() && *bounded.value == bytes, "bounded input did not preserve exact archive bytes");
  const auto changed = d::detail::read_archive_input(unicode, bytes.size() + 1);
  require(!changed.valid() && changed.error->code == d::ErrorCode::artifact_digest_mismatch,
      "changed observed archive size was accepted");
  // Installation passes these already-verified bytes. Replacing the download
  // path cannot replace the bytes subsequently interpreted by the extractor.
  std::ofstream(unicode, std::ios::binary | std::ios::trunc) << "replacement input";
  byte_case("detached-verified-bytes", bytes, true);
  const auto zip_case = [&](const char *name, std::string_view input, std::optional<d::ErrorCode> expected = {})
  {
    const auto result = extractor.extract_verified_bytes(d::ArchiveFormat::zip, input, fixture.root / name);
    if (expected)
      require(!result.valid() && result.error && result.error->code == *expected, name);
    else if (!result.valid()) throw std::runtime_error(std::string{name} + ": " + result.error->message);
  };
  const auto unsafe = d::ErrorCode::unsafe_archive, unavailable = d::ErrorCode::unsupported_archive;
  const auto stored = zip({{"bin/vix.exe", "native binary"}});
  const auto directoryOffset = stored.size() - 22 - 46 - std::string_view{"bin/vix.exe"}.size();
  zip_case("zip-stored", stored);
  require(read(fixture.root / "zip-stored/bin/vix.exe") == "native binary", "stored ZIP bytes changed");
  zip_case("zip-deflate", zip({{"bin/vix.exe", std::string(8192, 'a'), 8}, {"empty.txt", {}, 8},
      {"include/\xc3\xa9 header.hpp", "Unicode payload", 8, 0x0800u}}));
  require(read(fixture.root / "zip-deflate" / fs::path{u8"include/\u00e9 header.hpp"}) == "Unicode payload",
      "ZIP Unicode path or payload changed");
  zip_case("zip-empty-file", zip({{"empty.txt", {}}}));
  zip_case("zip-directory", zip({{"include/", {}, 0, 0, 0040755}, {"include/api.hpp", "header"}}));
  zip_case("zip-empty", zip({}), unsafe);
  zip_case("zip-truncated", std::string_view{stored}.substr(0, stored.size() - 1), unsafe);
  zip_case("zip-trailing", stored + "junk", unsafe);
  zip_case("zip-prefixed", "junk" + stored, unsafe);
  auto damaged = stored; damaged[30 + std::string_view{"bin/vix.exe"}.size()] ^= 1;
  zip_case("zip-crc", damaged, unsafe);
  damaged = stored; damaged[30] = 'x'; zip_case("zip-header-name", damaged, unsafe);
  damaged = stored; replace_le(damaged, 18, 1, 4); zip_case("zip-header-size", damaged, unsafe);
  damaged = stored; replace_le(damaged, stored.size() - 22 + 4, 1, 2); zip_case("zip-multi-disk", damaged, unavailable);
  damaged = stored; replace_le(damaged, directoryOffset + 24, 0xffffffffu, 4); zip_case("zip64", damaged, unavailable);
  zip_case("zip-encrypted", zip({{"file", "payload", 0, 1}}), unavailable);
  zip_case("zip-descriptor", zip({{"file", "payload", 0, 8}}), unavailable);
  zip_case("zip-unknown-method", zip({{"file", "payload", 99}}), unavailable);
  zip_case("zip-legacy-unicode", zip({{"\xc3\xa9.txt", "payload"}}), unavailable);
  zip_case("zip-malformed-unicode", zip({{"\xff.txt", "payload", 0, 0x0800u}}), unsafe);
  zip_case("zip-traversal", zip({{"../outside", "payload"}}), unsafe);
  zip_case("zip-drive", zip({{"C:/outside", "payload"}}), unsafe);
  zip_case("zip-backslash", zip({{"dir\\file", "payload"}}), unsafe);
  zip_case("zip-device", zip({{"NUL", "payload"}}), unsafe);
  zip_case("zip-null-name", zip({{std::string{"file\0hidden", 11}, "payload"}}), unsafe);
  zip_case("zip-duplicate", zip({{"file", "a"}, {"file", "b"}}), unsafe);
  zip_case("zip-case", zip({{"Include/a", "a"}, {"include/b", "b"}}), unsafe);
  zip_case("zip-type", zip({{"dir", "file"}, {"dir/file", "nested"}}), unsafe);
  zip_case("zip-symlink", zip({{"link", "target", 0, 0, 0120755}}), unsafe);
  damaged = zip({{"file", std::string(4096, 'a'), 8}});
  const auto compressedDirectory = damaged.size() - 22 - 46 - 4;
  replace_le(damaged, 22, 1, 4); replace_le(damaged, compressedDirectory + 24, 1, 4);
  zip_case("zip-expansion-bound", damaged, unsafe);
  struct LegacyExtractor final : d::ArchiveExtractor
  {
    unsigned pathCalls{0};
    d::Result<fs::path> extract(d::ArchiveFormat, const fs::path &, const fs::path &output) override
    { ++pathCalls; return {output, {}}; }
  } legacy;
  const auto unsupported = legacy.extract_verified_bytes(d::ArchiveFormat::tar_gz, bytes, fixture.root / "legacy");
  require(!unsupported.valid() && unsupported.error->code == d::ErrorCode::unsupported_archive && legacy.pathCalls == 0,
      "legacy adapter bypassed the verified-byte installation boundary");
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
{
  std::vector<std::string> storage;
  std::vector<char *> arguments;
  storage.reserve(static_cast<std::size_t>(argc));
  for (int index = 0; index < argc; ++index)
  {
    const auto bytes = fs::path{argv[index]}.u8string();
    storage.emplace_back(bytes.begin(), bytes.end());
  }
  for (auto &value : storage) arguments.push_back(value.data());
  arguments.push_back(nullptr);
  return archive_main(argc, arguments.data());
}
#else
int main(int argc, char **argv) { return archive_main(argc, argv); }
#endif
