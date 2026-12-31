#include <vix/cli/distribution/Runtime.hpp>
#include <vix/cli/util/Utf8.hpp>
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
  std::string tar_file(std::string_view name, std::string_view body)
  {
    std::array<char, 512> header{};
    require(name.size() < 100 && body.size() < 65536, "invalid fixture record");
    std::copy(name.begin(), name.end(), header.begin());
    std::copy_n("0000755", 7, header.begin() + 100);
    require(std::snprintf(header.data() + 124, 12, "%011o", static_cast<unsigned>(body.size())) == 11,
        "cannot encode fixture size");
    std::fill(header.begin() + 148, header.begin() + 156, ' ');
    header[156] = '0';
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
}

int main()
try
{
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
