#ifndef VIX_CLI_DISTRIBUTION_WINDOWS_USER_PATH_HPP
#define VIX_CLI_DISTRIBUTION_WINDOWS_USER_PATH_HPP
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#endif
#include "JunctionData.hpp"
#include <functional>
#include <vix/engine/detail/tomlplusplus/toml.hpp>
#include <sstream>
#include <memory>
#include <optional>
#ifdef _WIN32
#include "WindowsJunction.hpp"
#include <sddl.h>
#endif
namespace vix::cli::distribution::detail
{
  struct WindowsUserPathValue
  {
    bool expand{false};
    std::u16string text;
    bool operator==(const WindowsUserPathValue &) const = default;
  };
  struct WindowsUserPathChange
  {
    std::u16string directory;
    std::optional<WindowsUserPathValue> before, after;
    bool operator==(const WindowsUserPathChange &) const = default;
    bool changed() const { return before != after; }
  };
  inline bool valid_user_path_text(std::u16string_view text)
  {
    if (text.size() > 32766 || text.find(u'\0') != text.npos) return false;
    for (std::size_t index = 0; index < text.size(); ++index)
    {
      const auto unit = text[index];
      if (unit >= 0xd800 && unit <= 0xdbff)
      {
        if (++index == text.size() || text[index] < 0xdc00 || text[index] > 0xdfff) return false;
      }
      else if ((unit >= 0xdc00 && unit <= 0xdfff) || unit < 32 || unit == 127) return false;
    }
    return true;
  }
  inline bool same_user_path_entry(std::u16string_view left, std::u16string_view right)
  {
    const auto trim = [](std::u16string_view value) {
      if (value.size() >= 2 && value.front() == u'"' && value.back() == u'"') value = value.substr(1, value.size() - 2);
      while (value.size() > 3 && (value.back() == u'\\' || value.back() == u'/')) value.remove_suffix(1);
      return value;
    };
    left = trim(left); right = trim(right);
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index)
    {
      const auto fold = [](char16_t value) {
        if (value == u'/') return u'\\';
        return value >= u'a' && value <= u'z' ? static_cast<char16_t>(value - u'a' + u'A') : value;
      };
      if (fold(left[index]) != fold(right[index])) return false;
    }
    return true;
  }
  inline Result<WindowsUserPathChange> plan_windows_user_path(std::u16string directory,
      std::optional<WindowsUserPathValue> before)
  {
    const auto reject = [](const char *message) -> Result<WindowsUserPathChange>
    { return {{}, Error{ErrorCode::executable_exposure_failed, message}}; };
    if (!local_junction_target(directory) || directory.size() > 4088 || !valid_user_path_text(directory) ||
        directory.find_first_of(u";\"") != directory.npos || (before && !valid_user_path_text(before->text)))
      return reject("Windows user PATH requires bounded valid text and a representable absolute local managed directory");
    WindowsUserPathChange result{std::move(directory), before, before};
    if (before)
    {
      std::u16string_view remaining = before->text;
      for (;;)
      {
        const auto end = remaining.find(u';');
        if (same_user_path_entry(remaining.substr(0, end), result.directory)) return {std::move(result), {}};
        if (end == remaining.npos) break;
        remaining.remove_prefix(end + 1);
      }
      if (before->expand && result.directory.find(u'%') != result.directory.npos)
        return reject("managed directory percent signs cannot be added without changing the existing expandable PATH policy");
    }
    WindowsUserPathValue after{before ? before->expand : false, result.directory};
    if (before && !before->text.empty()) after.text += u';' + before->text;
    if (!valid_user_path_text(after.text)) return reject("Windows user PATH would exceed its supported size");
    result.after = std::move(after);
    return {std::move(result), {}};
  }
  inline std::string user_path_hex(std::u16string_view value)
  {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result; result.reserve(value.size() * 4);
    for (const auto unit : value)
      for (unsigned shift : {12u, 8u, 4u, 0u}) result.push_back(digits[(static_cast<unsigned>(unit) >> shift) & 15u]);
    return result;
  }
  inline std::optional<std::u16string> user_path_unhex(std::string_view value)
  {
    if (value.size() % 4 || value.size() > 32766 * 4) return std::nullopt;
    std::u16string result; result.reserve(value.size() / 4);
    for (std::size_t offset = 0; offset < value.size(); offset += 4)
    {
      unsigned unit = 0;
      for (unsigned index = 0; index < 4; ++index)
      {
        const auto byte = value[offset + index];
        if (!((byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'f'))) return std::nullopt;
        unit = (unit << 4u) | static_cast<unsigned>(byte <= '9' ? byte - '0' : byte - 'a' + 10);
      }
      result.push_back(static_cast<char16_t>(unit));
    }
    if (!valid_user_path_text(result)) return std::nullopt;
    return result;
  }
  // Recovery intent only, never a certificate that registry publication succeeded.
  // UTF-16 units are encoded losslessly; no path/locale normalization is applied
  // to existing environment text. Consumers must reobserve the actual registry.
  inline Result<std::string> serialize_windows_user_path_intent(const WindowsUserPathChange &change)
  {
    const auto expected = plan_windows_user_path(change.directory, change.before);
    if (!expected.valid() || !change.changed() || *expected.value != change)
      return {{}, Error{ErrorCode::invalid_receipt, "Windows PATH recovery intent does not match the managed change"}};
    toml::table document{{"format", 1}, {"directory", user_path_hex(change.directory)},
        {"before-present", change.before.has_value()}, {"before-expand", change.before ? change.before->expand : false},
        {"before", user_path_hex(change.before ? change.before->text : std::u16string{})},
        {"after-expand", change.after->expand}, {"after", user_path_hex(change.after->text)}};
    std::ostringstream text; text << document;
    return {text.str(), {}};
  }
  inline Result<WindowsUserPathChange> parse_windows_user_path_intent(std::string_view bytes)
  try
  {
    const auto reject = []() -> Result<WindowsUserPathChange>
    { return {{}, Error{ErrorCode::invalid_receipt, "Windows PATH recovery intent is invalid or unsupported"}}; };
    if (bytes.size() > 1024 * 1024) return reject();
    const auto document = toml::parse(bytes);
    if (document.size() != 7 || document["format"].value<std::int64_t>() != 1 ||
        !document["directory"].is_string() || !document["before-present"].is_boolean() ||
        !document["before-expand"].is_boolean() || !document["before"].is_string() ||
        !document["after-expand"].is_boolean() || !document["after"].is_string()) return reject();
    const auto directory = user_path_unhex(*document["directory"].value<std::string>());
    const auto before = user_path_unhex(*document["before"].value<std::string>());
    const auto after = user_path_unhex(*document["after"].value<std::string>());
    if (!directory || !before || !after) return reject();
    const bool present = *document["before-present"].value<bool>();
    const bool expand = *document["before-expand"].value<bool>();
    if (!present && (expand || !before->empty())) return reject();
    WindowsUserPathChange change{*directory, present ? std::optional{WindowsUserPathValue{expand, *before}} : std::nullopt,
        WindowsUserPathValue{*document["after-expand"].value<bool>(), *after}};
    const auto valid = serialize_windows_user_path_intent(change);
    if (!valid.valid()) return reject();
    return {std::move(change), {}};
  }
  catch (const std::exception &)
  { return {{}, Error{ErrorCode::invalid_receipt, "Windows PATH recovery intent could not be parsed"}}; }

  inline Result<std::optional<WindowsUserPathValue>> plan_windows_user_path_removal(
      const WindowsUserPathChange &installed, const std::optional<WindowsUserPathValue> &current)
  {
    if (!serialize_windows_user_path_intent(installed).valid() || (current && !valid_user_path_text(current->text)))
      return {{}, Error{ErrorCode::invalid_receipt, "Windows PATH removal requires valid managed ownership and current text"}};
    if (current == installed.after) return {std::make_optional(installed.before), {}};
    if (!current) return {std::make_optional(current), {}};
    WindowsUserPathValue remaining{current->expand, {}};
    std::size_t removed = 0, kept = 0;
    std::u16string_view text = current->text;
    for (;;)
    {
      const auto end = text.find(u';');
      const auto entry = text.substr(0, end);
      if (same_user_path_entry(entry, installed.directory)) ++removed;
      else
      {
        if (kept++) remaining.text += u';';
        remaining.text += entry;
      }
      if (end == text.npos) break;
      text.remove_prefix(end + 1);
    }
    if (removed > 1)
      return {{}, Error{ErrorCode::executable_exposure_failed, "Windows user PATH contains ambiguous duplicate managed entries; existing environment was preserved"}};
    return {std::make_optional(removed ? std::optional{std::move(remaining)} : current), {}};
  }
#ifdef _WIN32
  struct UserPathRegistryKey
  {
    HKEY value{nullptr};
    ~UserPathRegistryKey() { if (value) RegCloseKey(value); }
    UserPathRegistryKey() = default;
    UserPathRegistryKey(const UserPathRegistryKey &) = delete;
    UserPathRegistryKey &operator=(const UserPathRegistryKey &) = delete;
  };
  inline std::wstring user_path_wide(std::u16string_view text)
  {
    static_assert(sizeof(wchar_t) == sizeof(char16_t));
    std::wstring value; value.reserve(text.size());
    for (const auto unit : text) value.push_back(static_cast<wchar_t>(unit));
    return value;
  }
  inline Result<std::optional<WindowsUserPathValue>> read_windows_user_path(HKEY key)
  {
    const auto reject = []() -> Result<std::optional<WindowsUserPathValue>>
    { return {{}, Error{ErrorCode::executable_exposure_failed, "Windows user PATH could not be observed safely"}}; };
    DWORD kind = 0, bytes = 0;
    auto status = RegQueryValueExW(key, L"Path", nullptr, &kind, nullptr, &bytes);
    if (status == ERROR_FILE_NOT_FOUND) return {std::make_optional(std::optional<WindowsUserPathValue>{}), {}};
    if (status != ERROR_SUCCESS || (kind != REG_SZ && kind != REG_EXPAND_SZ) || bytes < 2 || bytes > 65534 || bytes % 2) return reject();
    std::vector<wchar_t> value(static_cast<std::size_t>(bytes / 2));
    const auto expectedBytes = bytes, expectedKind = kind;
    status = RegQueryValueExW(key, L"Path", nullptr, &kind, reinterpret_cast<BYTE *>(value.data()), &bytes);
    if (status != ERROR_SUCCESS || bytes != expectedBytes || kind != expectedKind || value.back() != L'\0' ||
        std::find(value.begin(), value.end() - 1, L'\0') != value.end() - 1) return reject();
    WindowsUserPathValue result; result.expand = kind == REG_EXPAND_SZ;
    for (auto next = value.begin(); next != value.end() - 1; ++next) result.text.push_back(static_cast<char16_t>(*next));
    if (!valid_user_path_text(result.text)) return reject();
    return {std::make_optional(std::optional{std::move(result)}), {}};
  }
  // Per-user cross-session serialization uses the ordinary mutex namespace:
  // https://learn.microsoft.com/windows/win32/termserv/kernel-object-namespaces
  struct UserPathMutex
  {
    HANDLE value{nullptr};
    bool owned{false};
    ~UserPathMutex() { if (owned) ReleaseMutex(value); if (value) CloseHandle(value); }
    UserPathMutex() = default;
    UserPathMutex(const UserPathMutex &) = delete;
    UserPathMutex &operator=(const UserPathMutex &) = delete;
    bool acquire()
    {
      HANDLE token = nullptr;
      if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
      JunctionHandle tokenOwner{token};
      DWORD bytes = 0;
      if (GetTokenInformation(token, TokenUser, nullptr, 0, &bytes) || GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
          bytes < sizeof(TOKEN_USER) || bytes > 65536) return false;
      std::vector<unsigned char> data(bytes);
      const bool read = GetTokenInformation(token, TokenUser, data.data(), bytes, &bytes) != 0;
      tokenOwner.close();
      if (!read) return false;
      LPWSTR sid = nullptr;
      if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(data.data())->User.Sid, &sid)) return false;
      const auto release = [](wchar_t *allocation) { LocalFree(allocation); };
      const std::unique_ptr<wchar_t, decltype(release)> sidOwner{sid, release};
      const std::wstring name = std::wstring{L"Global\\Vix.UserEnvironmentPath."} + sid;
      value = CreateMutexW(nullptr, FALSE, name.c_str());
      if (!value) return false;
      const auto state = WaitForSingleObject(value, 30000u);
      owned = state == WAIT_OBJECT_0 || state == WAIT_ABANDONED;
      return owned;
    }
  };
  // Called only inside the existing managed install transaction. The fixed
  // internal callback persists recovery intent before the atomic registry-value
  // write. Other Vix installers serialize by current user across roots/sessions;
  // external registry writers do not participate in that cooperative lock.
  inline Result<Unit> register_windows_user_path(std::u16string directory,
      const std::function<Result<Unit>(const WindowsUserPathChange &)> &persist)
  {
    UserPathMutex mutex;
    if (!mutex.acquire()) return {{}, Error{ErrorCode::executable_exposure_failed, "Windows user PATH installation lock is unavailable"}};
    UserPathRegistryKey key;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Environment", 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE,
        nullptr, &key.value, nullptr) != ERROR_SUCCESS)
      return {{}, Error{ErrorCode::executable_exposure_failed, "Windows user environment cannot be opened for managed PATH registration"}};
    const auto before = read_windows_user_path(key.value);
    if (!before.valid()) return {{}, before.error};
    const auto change = plan_windows_user_path(std::move(directory), *before.value);
    if (!change.valid()) return {{}, change.error};
    if (!change.value->changed()) return {Unit{}, {}};
    const auto saved = persist(*change.value);
    if (!saved.valid()) return saved;
    const auto observed = read_windows_user_path(key.value);
    if (!observed.valid() || *observed.value != change.value->before)
      return {{}, Error{ErrorCode::executable_exposure_failed, "Windows user PATH changed before registration; existing environment was preserved"}};
    const auto text = user_path_wide(change.value->after->text);
    if (RegSetValueExW(key.value, L"Path", 0, change.value->after->expand ? REG_EXPAND_SZ : REG_SZ,
        reinterpret_cast<const BYTE *>(text.c_str()), static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t))) != ERROR_SUCCESS)
      return {{}, Error{ErrorCode::executable_exposure_failed, "Windows user PATH registration failed; recovery intent is preserved"}};
    return {Unit{}, {}};
  }

  inline Result<Unit> remove_windows_user_path(const WindowsUserPathChange &installed)
  {
    UserPathMutex mutex;
    if (!mutex.acquire()) return {{}, Error{ErrorCode::executable_exposure_failed, "Windows user PATH removal lock is unavailable"}};
    UserPathRegistryKey key;
    const auto opened = RegOpenKeyExW(HKEY_CURRENT_USER, L"Environment", 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key.value);
    if (opened == ERROR_FILE_NOT_FOUND) return {Unit{}, {}};
    if (opened != ERROR_SUCCESS)
      return {{}, Error{ErrorCode::executable_exposure_failed, "Windows user environment cannot be opened for managed PATH removal"}};
    const auto before = read_windows_user_path(key.value);
    if (!before.valid()) return {{}, before.error};
    const auto removal = plan_windows_user_path_removal(installed, *before.value);
    if (!removal.valid()) return {{}, removal.error};
    if (*removal.value == *before.value) return {Unit{}, {}};
    const auto observed = read_windows_user_path(key.value);
    if (!observed.valid() || *observed.value != *before.value)
      return {{}, Error{ErrorCode::executable_exposure_failed, "Windows user PATH changed before removal; existing environment was preserved"}};
    LSTATUS status = ERROR_SUCCESS;
    if (!removal.value->has_value()) status = RegDeleteValueW(key.value, L"Path");
    else
    {
      const auto text = user_path_wide((*removal.value)->text);
      status = RegSetValueExW(key.value, L"Path", 0, (*removal.value)->expand ? REG_EXPAND_SZ : REG_SZ,
          reinterpret_cast<const BYTE *>(text.c_str()), static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t)));
    }
    if (status != ERROR_SUCCESS && status != ERROR_FILE_NOT_FOUND)
      return {{}, Error{ErrorCode::executable_exposure_failed, "Windows user PATH removal failed; recovery intent is preserved"}};
    return {Unit{}, {}};
  }
#endif
}
#endif
