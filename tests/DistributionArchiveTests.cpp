#include <vix/cli/distribution/Runtime.hpp>

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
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
  struct Fixture
  {
    fs::path root;
    Fixture()
    {
      std::random_device random;
      for (unsigned attempt = 0; attempt != 128; ++attempt)
      {
        const auto candidate = fs::temp_directory_path() / ("vix-distribution-archive-" + std::to_string(random()));
        if (fs::create_directory(candidate))
        {
          root = candidate;
          return;
        }
      }
      throw std::runtime_error("cannot claim isolated archive fixture");
    }
    ~Fixture()
    {
      std::error_code ignored;
      for (fs::recursive_directory_iterator entry(root, ignored), end; entry != end && !ignored; entry.increment(ignored))
        if (fs::is_regular_file(entry->symlink_status(ignored)))
          fs::permissions(entry->path(), fs::perms::owner_write, fs::perm_options::add, ignored);
      fs::remove_all(root, ignored);
    }
  };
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
}

int main()
try
{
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
  return 0;
}
catch (const std::exception &error)
{
  std::cerr << error.what() << '\n';
  return 1;
}
