#include <vix/cli/build/ElfDynamicInfo.hpp>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>
#include <unistd.h>

int main(int argc, char **argv)
{
  assert(argc == 2);
  std::string diagnostic;
  auto library = vix::cli::build::inspect_elf_dynamic(argv[1], diagnostic);
  assert(library && library->soname == "libvix_cli_elf_soname_fixture.so.3");

  auto executable = vix::cli::build::inspect_elf_dynamic(argv[0], diagnostic);
  assert(executable && !executable->soname);

  const auto template_path = (std::filesystem::temp_directory_path() /
      "vix-malformed-elf-XXXXXX").string();
  std::vector<char> writable(template_path.begin(), template_path.end());
  writable.push_back('\0');
  const int descriptor = ::mkstemp(writable.data());
  assert(descriptor >= 0);
  const auto malformed = std::filesystem::path(writable.data());
  assert(::write(descriptor, "not an ELF file", 15) == 15);
  assert(::close(descriptor) == 0);
  auto rejected = vix::cli::build::inspect_elf_dynamic(malformed, diagnostic);
  assert(!rejected && !diagnostic.empty());
  std::filesystem::remove(malformed);
}
