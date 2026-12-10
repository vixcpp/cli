#include <vix/tls/TlsConfig.hpp>

#include <iostream>
#include <utility>

int main()
{
  vix::tls::TlsClientOptions options;
  options.expected_peer = {vix::tls::PeerIdentityKind::dns_name, "localhost"};
  options.use_system_trust = true;
  auto config = vix::tls::TlsClientConfig::create(std::move(options));
  if (!config)
  {
    std::cerr << config.error().message() << '\n';
    return 1;
  }
  std::cout << "TLS_CONFIG_OK\n";
  return 0;
}
