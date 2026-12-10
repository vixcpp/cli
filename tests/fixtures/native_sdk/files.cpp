#include <vix/files/Files.hpp>
#include <iostream>
int main() {
  auto path = vix::files::Path::from_utf8("native-sdk-file.txt");
  if (!path) return 1;
  if (!vix::files::write_utf8(path.value(), "works", vix::files::WriteOptions::create_or_replace())) return 2;
  if (!vix::files::remove_file(path.value())) return 3;
  std::cout << "FILES_OK\n";
}

// trace forced rebuild
