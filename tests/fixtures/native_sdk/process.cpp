#include <vix/process/ProcessDomain.hpp>
#include <iostream>
int main() {
  auto executable = vix::process::Executable::search_path("sh");
  if (!executable) return 1;
  vix::process::ProcessSpec spec(executable.take());
  if (!spec.add_argument("-c") || !spec.add_argument("exit 7")) return 2;
  auto child = vix::process::spawn(std::move(spec));
  if (!child) return 3;
  auto status = child.value().wait();
  if (!status || status.value().exit_code() != 7) return 4;
  std::cout << "PROCESS_OK\n";
}
