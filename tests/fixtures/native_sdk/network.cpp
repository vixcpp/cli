#include <vix/network/Address.hpp>
#include <vix/network/Endpoint.hpp>
#include <vix/network/Provider.hpp>
#include <vix/network/TcpConnection.hpp>
#include <vix/network/TcpListener.hpp>
#include <array>
#include <iostream>
int main() {
  auto made = vix::network::Provider::create();
  if (!made) return 1;
  auto provider = made.take();
  auto address = vix::network::Address::parse("127.0.0.1");
  if (!address) return 2;
  auto endpoint = vix::network::Endpoint::create(address.take(), 0);
  if (!endpoint) return 3;
  auto listening = provider.listen(endpoint.value());
  if (!listening) return 4;
  auto listener = listening.take();
  auto local = listener.local_endpoint();
  if (!local) return 5;
  auto connected = vix::network::run(provider, provider.connect(local.value()));
  if (!connected || connected.value().status() != vix::CompletionStatus::Success) return 6;
  auto client = connected.take().take();
  auto accepted = vix::network::run(provider, listener.accept());
  if (!accepted || accepted.value().status() != vix::CompletionStatus::Success) return 7;
  auto server = accepted.take().take();
  std::array<std::byte, 4> sent{std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};
  auto send = vix::network::run(provider, client.send(sent));
  if (!send || send.value().status() != vix::CompletionStatus::Success) return 8;
  std::array<std::byte, 4> received{};
  auto recv = vix::network::run(provider, server.receive(received));
  if (!recv || recv.value().status() != vix::CompletionStatus::Success || received != sent) return 9;
  (void)listener.close();
  (void)provider.shutdown();
  std::cout << "NETWORK_OK\n";
}
