#include <vix/tls/TlsConfig.hpp>

#include <utility>

int tls_shared_value()
{
  vix::tls::TlsClientOptions options;
  options.expected_peer = {vix::tls::PeerIdentityKind::dns_name, "localhost"};
  auto config = vix::tls::TlsClientConfig::create(std::move(options));
  return config ? 77 : 0;
}
