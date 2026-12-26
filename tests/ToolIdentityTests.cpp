#include <vix/cli/build/ToolIdentity.hpp>
#include <vix/cli/util/Fs.hpp>
#include <vix/env/Get.hpp>
#include <vix/env/Set.hpp>
#include <vix/env/Unset.hpp>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

namespace
{
  namespace fs = std::filesystem;

  class EnvironmentGuard
  {
  public:
    explicit EnvironmentGuard(std::string key) : key_(std::move(key))
    {
      const auto value = vix::env::get(key_);
      if (value) previous_ = value.value();
    }
    ~EnvironmentGuard()
    {
      if (previous_) (void)vix::env::set(key_, *previous_);
      else (void)vix::env::unset(key_);
    }
    void set(const std::string &value) { assert(!vix::env::set(key_, value)); }
    void unset() { assert(!vix::env::unset(key_)); }
  private:
    std::string key_;
    std::optional<std::string> previous_;
  };

  class TemporaryDirectory
  {
  public:
    TemporaryDirectory()
    {
      path = fs::temp_directory_path() / ("vix-tool-identity-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()));
      assert(fs::create_directory(path));
    }
    ~TemporaryDirectory()
    {
      std::error_code ec;
      fs::remove_all(path, ec);
    }
    fs::path path;
  };

  void write_tool(const fs::path &path, const std::string &text, bool executable)
  {
    std::ofstream output(path);
    output << text;
    output.close();
#ifndef _WIN32
    std::error_code ec;
    fs::permissions(path, executable ? fs::perms::owner_all :
        fs::perms::owner_read | fs::perms::owner_write,
        fs::perm_options::replace, ec);
    assert(!ec);
#else
    (void)executable;
#endif
  }
}

int main()
{
  EnvironmentGuard path{"PATH"};
  TemporaryDirectory temporary;
  const auto first = temporary.path / "first";
  const auto second = temporary.path / "second";
  fs::create_directory(first);
  fs::create_directory(second);
#ifndef _WIN32
  write_tool(first / "selected", "#!/bin/sh\nexit 0\n", false);
  write_tool(second / "selected", "#!/bin/sh\nexit 0\n", true);
  path.set(first.string() + ":" + second.string());
  const auto selected = vix::cli::util::resolve_executable_on_path("selected");
  assert(selected == second / "selected");
  assert(vix::cli::build::executable_file_identity("selected").find(
      (second / "selected").string()) != std::string::npos);

  fs::remove(first / "selected");
  fs::create_symlink(second / "selected", first / "selected");
  assert(vix::cli::util::resolve_executable_on_path("selected") == first / "selected");
  const auto symlinkIdentity = vix::cli::build::executable_file_identity("selected");
  assert(symlinkIdentity.find((first / "selected").string() + "->" +
      (second / "selected").string()) != std::string::npos);

  const auto previous = fs::current_path();
  fs::current_path(temporary.path);
  write_tool(temporary.path / "local", "#!/bin/sh\nexit 0\n", true);
  path.set(":" + second.string());
  assert(vix::cli::util::resolve_executable_on_path("local") == temporary.path / "local");
  path.set("");
  assert(vix::cli::util::resolve_executable_on_path("local") == temporary.path / "local");
  fs::current_path(previous);

  path.unset();
  assert(vix::cli::util::resolve_executable_on_path("sh"));
  assert(!vix::cli::util::resolve_executable_on_path("missing-vix-tool-identity"));

  const auto linker = temporary.path / "custom-ld";
  write_tool(linker, "#!/bin/sh\nexit 0\n", true);
  const auto alternateLinker = temporary.path / "alternate-ld";
  write_tool(alternateLinker, "#!/bin/sh\nexit 0\n", true);
  const auto marker = temporary.path / "driver-was-run";
  const auto driver = temporary.path / "driver";
  write_tool(driver, "#!/bin/sh\ntouch '" + marker.string() + "'\n", true);
  assert(vix::cli::build::linker_file_identity(driver.string(), "").starts_with(
      "compiler-script-linker:"));
  assert(!fs::exists(marker));

  if (const auto compiler = vix::cli::util::resolve_executable_on_path("c++"))
  {
    fs::create_symlink(linker, second / "ld");
    fs::create_symlink(alternateLinker, second / "ld.mold");
    const std::vector<std::string> prefix{"-B" + second.string() + "/"};
    assert(vix::cli::build::linker_file_identity(compiler->string(), "", prefix) ==
        vix::cli::build::executable_file_identity((second / "ld").string()));
    assert(vix::cli::build::linker_file_identity(compiler->string(), "mold", prefix) ==
        vix::cli::build::executable_file_identity((second / "ld.mold").string()));
  }
#else
  write_tool(second / "selected", "not an executable", false);
  write_tool(second / "selected.EXE", "tool", true);
  EnvironmentGuard pathext{"PATHEXT"};
  pathext.set(".EXE;.BAT");
  path.set(second.string());
  assert(vix::cli::util::resolve_executable_on_path("selected") == second / "selected.EXE");
#endif
  return 0;
}
