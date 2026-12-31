#ifndef VIX_CLI_NATIVE_PACKAGE_USER_STORAGE_HPP
#define VIX_CLI_NATIVE_PACKAGE_USER_STORAGE_HPP

#include <vix/env/GetNative.hpp>
#include <filesystem>
#include <string_view>

namespace vix::cli::project::native::detail
{
  // Keep filesystem locators in the OS-native encoding. In particular, reading
  // Windows profile paths through the narrow CRT can lose Unicode characters.
  inline std::filesystem::path package_environment_path(std::string_view name)
  {
    const auto value = vix::env::get_native(name);
    return value && !value.value().empty() ? std::filesystem::path{value.value()} : std::filesystem::path{};
  }

  enum class PackageUserStorage { cache, state, configuration };

  inline std::filesystem::path package_user_storage_root(PackageUserStorage kind)
  {
    const auto xdg = package_environment_path(kind == PackageUserStorage::cache ? "XDG_CACHE_HOME" :
        kind == PackageUserStorage::state ? "XDG_STATE_HOME" : "XDG_CONFIG_HOME");
    if (!xdg.empty()) return xdg / "vix";
    // Preserve the established XDG/HOME layout, including Windows users who
    // explicitly selected it. Add native Windows defaults only as a fallback.
    const auto home = package_environment_path("HOME");
    if (!home.empty())
      return (kind == PackageUserStorage::cache ? home / ".cache" :
          kind == PackageUserStorage::state ? home / ".local" / "state" : home / ".config") / "vix";
#ifdef _WIN32
    auto base = package_environment_path(kind == PackageUserStorage::configuration ? "APPDATA" : "LOCALAPPDATA");
    if (base.empty())
    {
      auto profile = package_environment_path("USERPROFILE");
      if (profile.empty())
      {
        const auto drive = package_environment_path("HOMEDRIVE");
        const auto tail = package_environment_path("HOMEPATH");
        if (!drive.empty() && !tail.empty()) profile = std::filesystem::path{drive.native() + tail.native()};
      }
      if (profile.empty()) return {};
      base = profile / "AppData" / (kind == PackageUserStorage::configuration ? "Roaming" : "Local");
    }
    return kind == PackageUserStorage::state ? base / "vix" / "state" : base / "vix";
#else
    return {};
#endif
  }
}
#endif
