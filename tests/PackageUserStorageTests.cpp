#include "../src/project/native/PackageUserStorage.hpp"
#include <array>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;
namespace d = vix::cli::project::native::detail;
namespace
{
  void require(bool value, const char *message)
  { if (!value) throw std::runtime_error(message); }

  bool set(const std::string &name, const std::optional<fs::path::string_type> &value) noexcept
  {
#ifdef _WIN32
    const std::wstring key{name.begin(), name.end()};
    if (SetEnvironmentVariableW(key.c_str(), value ? value->c_str() : nullptr) != 0) return true;
    return !value && GetLastError() == ERROR_ENVVAR_NOT_FOUND;
#else
    return value ? setenv(name.c_str(), value->c_str(), 1) == 0 : unsetenv(name.c_str()) == 0;
#endif
  }

  struct Environment
  {
    std::vector<std::pair<std::string, std::optional<fs::path::string_type>>> original;
    explicit Environment(const std::vector<std::string> &names)
    {
      for (const auto &name : names)
      {
        const auto value = vix::env::get_native(name);
        original.emplace_back(name, value ? std::optional{value.value()} : std::nullopt);
      }
    }
    ~Environment()
    { for (const auto &[name, value] : original) if (!set(name, value)) std::abort(); }
    void clear()
    { for (const auto &[name, ignored] : original) { (void)ignored; require(set(name, {}), "cannot clear fixture environment"); } }
  };
}

int main() try
{
  Environment environment{{"XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_CONFIG_HOME", "HOME",
      "LOCALAPPDATA", "APPDATA", "USERPROFILE", "HOMEDRIVE", "HOMEPATH"}};
  environment.clear();
  for (const auto kind : {d::PackageUserStorage::cache, d::PackageUserStorage::state, d::PackageUserStorage::configuration})
    require(d::package_user_storage_root(kind).empty(), "missing user environment selected project-relative storage");
  const fs::path home{u8"user home \u03a9"};
  require(set("HOME", home.native()), "cannot select fixture home");
  require(d::package_user_storage_root(d::PackageUserStorage::cache) == home / ".cache/vix", "HOME cache layout changed");
  require(d::package_user_storage_root(d::PackageUserStorage::state) == home / ".local/state/vix", "HOME state layout changed");
  require(d::package_user_storage_root(d::PackageUserStorage::configuration) == home / ".config/vix", "HOME configuration layout changed");
  const std::array<std::pair<const char *, d::PackageUserStorage>, 3> mappings{{
      {"XDG_CACHE_HOME", d::PackageUserStorage::cache}, {"XDG_STATE_HOME", d::PackageUserStorage::state},
      {"XDG_CONFIG_HOME", d::PackageUserStorage::configuration}}};
  for (const auto &[name, kind] : mappings)
  {
    const auto selected = fs::path{u8"explicit \u00e9 \u03a9"} / name;
    require(set(name, selected.native()), "cannot select fixture XDG path");
    require(d::package_user_storage_root(kind) == selected / "vix", "XDG override lost native path bytes or precedence");
    require(set(name, fs::path::string_type{}), "cannot select empty XDG override");
    require(!d::package_user_storage_root(kind).empty(), "empty XDG override hid HOME fallback");
  }
  environment.clear();
#ifdef _WIN32
  const fs::path local{L"C:\\Users\\Storage \u03a9\\Local"};
  const fs::path roaming{L"C:\\Users\\Storage \u03a9\\Roaming"};
  require(set("LOCALAPPDATA", local.native()) && set("APPDATA", roaming.native()), "cannot select native application data");
  require(d::package_user_storage_root(d::PackageUserStorage::cache) == local / "vix", "Windows cache does not use local application data");
  require(d::package_user_storage_root(d::PackageUserStorage::state) == local / "vix/state", "Windows trusted state used roaming storage");
  require(d::package_user_storage_root(d::PackageUserStorage::configuration) == roaming / "vix", "Windows configuration fallback missing");
  environment.clear();
  const fs::path profile{L"C:\\Users\\Storage \u03a9"};
  require(set("USERPROFILE", profile.native()), "cannot select Windows user profile");
  require(d::package_user_storage_root(d::PackageUserStorage::cache) == profile / "AppData/Local/vix", "Windows profile cache fallback missing");
  require(d::package_user_storage_root(d::PackageUserStorage::state) == profile / "AppData/Local/vix/state", "Windows profile state fallback missing");
  require(d::package_user_storage_root(d::PackageUserStorage::configuration) == profile / "AppData/Roaming/vix", "Windows profile configuration fallback missing");
  environment.clear();
  require(set("HOMEDRIVE", std::wstring{L"C:"}) && set("HOMEPATH", std::wstring{L"\\Users\\Storage \u03a9"}), "cannot select Windows home components");
  require(d::package_user_storage_root(d::PackageUserStorage::cache) == profile / "AppData/Local/vix", "Windows home components were joined incorrectly");
#else
  require(set("USERPROFILE", fs::path{"ignored-windows-profile"}.native()), "cannot set foreign fixture variable");
  require(d::package_user_storage_root(d::PackageUserStorage::cache).empty(), "POSIX storage inherited a foreign Windows profile");
#endif
  std::cout << "Package user storage paths: PASS\n";
}
catch (const std::exception &error)
{ std::cerr << error.what() << '\n'; return 1; }
