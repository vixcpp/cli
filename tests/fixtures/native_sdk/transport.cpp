#include <vix/files/Files.hpp>
#include <vix/network/Provider.hpp>
int transport_value() {
  auto path = vix::files::Path::from_utf8("transport-file.txt");
  if (!path) return 1;
  if (!vix::files::write_utf8(path.value(), "x", vix::files::WriteOptions::create_or_replace())) return 2;
  if (!vix::files::remove_file(path.value())) return 3;
  auto provider = vix::network::Provider::create();
  if (!provider) return 4;
  return provider.value().shutdown() ? 42 : 5;
}
