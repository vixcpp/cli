#include <vix/crypto/signature.hpp>

#include <array>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

namespace
{
  bool write_file(const char *path, const void *data, std::size_t size)
  {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
    return output.good();
  }

  std::vector<std::uint8_t> read_file(const char *path)
  {
    std::ifstream input(path, std::ios::binary);
    if (!input.is_open())
      return {};
    const std::vector<char> bytes{std::istreambuf_iterator<char>{input}, std::istreambuf_iterator<char>{}};
    std::vector<std::uint8_t> result;
    result.reserve(bytes.size());
    for (const auto value : bytes)
      result.push_back(static_cast<std::uint8_t>(static_cast<unsigned char>(value)));
    return result;
  }
}

int main(int argc, char **argv)
{
  if (argc == 4 && std::string{argv[1]} == "--generate")
  {
    std::array<std::uint8_t, 32> publicKey{};
    std::array<std::uint8_t, 64> privateKey{};
    if (!vix::crypto::signature_keygen(vix::crypto::SignatureAlg::ed25519, publicKey, privateKey).ok())
      return 1;
    return write_file(argv[2], privateKey.data(), privateKey.size()) &&
      write_file(argv[3], publicKey.data(), publicKey.size()) ? 0 : 1;
  }
  if (argc == 5 && std::string{argv[1]} == "--sign")
  {
    const auto privateBytes = read_file(argv[2]);
    const auto message = read_file(argv[3]);
    if (privateBytes.size() != 64 || message.empty())
      return 2;
    std::array<std::uint8_t, 64> signature{};
    if (!vix::crypto::sign(vix::crypto::SignatureAlg::ed25519, privateBytes,
        std::span<const std::uint8_t>{message.data(), message.size()}, signature).ok())
      return 3;
    return write_file(argv[4], signature.data(), signature.size()) ? 0 : 1;
  }
  return 64;
}
