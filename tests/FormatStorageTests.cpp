#include <vix/cli/commands/fmt/Formatting.hpp>
#include <fstream>
#include <iostream>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#ifdef __APPLE__
#include <sys/acl.h>
#include <membership.h>
#endif
#endif

namespace f = vix::cli::formatting;
namespace fs = std::filesystem;
namespace
{
  void require(bool value, const char *message)
  {
    if (!value)
      throw std::runtime_error(message);
  }
  void write(const fs::path &path, const std::string &text)
  {
    std::ofstream out(path, std::ios::binary);
    out << text;
    require(static_cast<bool>(out), "fixture write");
  }
  template <class Action> void rejects(Action action, const char *message)
  {
    bool failed = false;
    try
    {
      action();
    }
    catch (const std::exception &)
    {
      failed = true;
    }
    require(failed, message);
  }
  void no_temporary(const fs::path &root)
  {
    for (const auto &entry : fs::directory_iterator(root))
      require(!entry.path().filename().string().starts_with(".vix-format-"), "temporary cleanup");
  }
} // namespace
int main(int argc, char **argv)
{
  fs::path root;
  try
  {
    require(argc == 1 || argc == 2, "test accepts one writable fixture parent");
    const auto parent = argc == 2 ? fs::path{argv[1]} : fs::temp_directory_path();
    // create_directory is exclusive; never overwrite another test's artifacts.
    for (unsigned i = 0; i < 100; ++i)
    {
      auto candidate = fs::absolute(parent / ("format-storage-" + std::to_string(i)));
      if (fs::create_directory(candidate))
      {
        root = candidate;
        break;
      }
    }
    require(!root.empty(), "fixture names exhausted");
    const auto file = root / "space source.cpp";
    write(file, "int x=1;\n");
    const auto before = f::snapshot(file);
    const auto time = fs::last_write_time(file);
    f::verify(file, before);
    f::commit(file, before, before.bytes);
    require(fs::last_write_time(file) == time && f::snapshot(file).inode == before.inode,
            "unchanged snapshot and commit preserve identity/time");
    f::commit(file, before, "int x = 1;\n");
    require(f::snapshot(file).bytes == "int x = 1;\n", "replacement bytes");
    no_temporary(root);
    auto current = f::snapshot(file);
    write(file, "user edit\n");
    rejects([&] { f::commit(file, current, "wrong\n"); }, "concurrent edit accepted");
    require(f::snapshot(file).bytes == "user edit\n", "edit preserved");
    current = f::snapshot(file);
    fs::rename(file, root / "held.cpp");
    write(file, current.bytes);
    rejects([&] { f::commit(file, current, "wrong\n"); }, "same bytes different identity accepted");
    fs::create_hard_link(file, root / "hard.cpp");
    rejects([&] { (void)f::snapshot(file); }, "hard link accepted");
    fs::remove(root / "hard.cpp");
    std::error_code linkError;
    fs::create_directory_symlink(root, root / "linked", linkError);
    if (linkError)
      std::cout << "UNEXECUTED symlink/reparse fixture: " << linkError.message() << '\n';
    else
    {
      rejects([&] { (void)f::snapshot(root / "linked" / file.filename()); },
              "linked ancestor accepted");
      fs::remove(root / "linked");
    }
#ifdef _WIN32
    require(SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_READONLY) != 0, "readonly fixture");
    current = f::snapshot(file);
    rejects([&] { f::commit(file, current, "wrong\n"); }, "readonly accepted");
    require(SetFileAttributesW(file.c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_ARCHIVE) != 0,
            "attribute fixture");
    current = f::snapshot(file);
    HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                              0, nullptr);
    require(held != INVALID_HANDLE_VALUE, "sharing fixture");
    rejects([&] { f::commit(file, current, "wrong\n"); }, "deny-delete failure accepted");
    CloseHandle(held);
    require(f::snapshot(file).bytes == current.bytes, "sharing failure changed original");
    no_temporary(root);
    FILETIME creation{}, access{}, modified{};
    held = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING, 0, nullptr);
    require(held != INVALID_HANDLE_VALUE && GetFileTime(held, &creation, &access, &modified),
            "creation time fixture");
    CloseHandle(held);
    constexpr SECURITY_INFORMATION security =
        OWNER_SECURITY_INFORMATION | GROUP_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION;
    DWORD needed{};
    GetFileSecurityW(file.c_str(), security, nullptr, 0, &needed);
    std::vector<unsigned char> descriptor(needed);
    require(needed && GetFileSecurityW(file.c_str(), security, descriptor.data(), needed, &needed),
            "security fixture");
    f::commit(file, current, "formatted\n");
    require(GetFileAttributesW(file.c_str()) == current.mode, "DOS attributes preserved");
    held = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING, 0, nullptr);
    FILETIME after{};
    require(held != INVALID_HANDLE_VALUE && GetFileTime(held, &after, nullptr, nullptr),
            "creation time readback");
    CloseHandle(held);
    require(CompareFileTime(&creation, &after) == 0, "creation time preserved");
    std::vector<unsigned char> actual(needed);
    require(GetFileSecurityW(file.c_str(), security, actual.data(), needed, &needed) &&
                actual == descriptor,
            "security preserved");
    write(fs::path(file.wstring() + L":extra"), "alternate");
    current = f::snapshot(file);
    rejects([&] { f::commit(file, current, "wrong\n"); }, "alternate stream accepted");
#else
    require(::chmod(file.c_str(), 0440) == 0, "readonly fixture");
    current = f::snapshot(file);
    rejects([&] { f::commit(file, current, "wrong\n"); }, "readonly accepted");
    require(::chmod(file.c_str(), 0640) == 0, "mode fixture");
#ifdef __APPLE__
    const char *name = "com.vix.format-test";
    require(::setxattr(file.c_str(), name, "value", 5, 0, 0) == 0, "xattr fixture");
    acl_t acl = ::acl_init(1);
    require(acl != nullptr, "ACL fixture");
    acl_entry_t entry{};
    acl_permset_t permissions{};
    uuid_t user{};
    require(::mbr_uid_to_uuid(::getuid(), user) == 0 && ::acl_create_entry(&acl, &entry) == 0 &&
                ::acl_set_tag_type(entry, ACL_EXTENDED_ALLOW) == 0 &&
                ::acl_set_qualifier(entry, user) == 0 &&
                ::acl_get_permset(entry, &permissions) == 0 &&
                ::acl_add_perm(permissions, ACL_READ_DATA) == 0 &&
                ::acl_set_permset(entry, permissions) == 0 &&
                ::acl_set_file(file.c_str(), ACL_TYPE_EXTENDED, acl) == 0,
            "nonempty ACL fixture");
    ssize_t aclLength{};
    char *aclText = ::acl_to_text(acl, &aclLength);
    require(aclText != nullptr, "ACL serialization");
    const std::string aclBefore(aclText, static_cast<std::size_t>(aclLength));
    ::acl_free(aclText);
    ::acl_free(acl);
#else
    const char *name = "user.vix-format-test";
    require(::setxattr(file.c_str(), name, "value", 5, 0) == 0, "xattr fixture");
#endif
    current = f::snapshot(file);
    f::commit(file, current, "formatted\n");
    auto updated = f::snapshot(file);
    require(updated.mode == current.mode && updated.uid == current.uid &&
                updated.gid == current.gid,
            "mode/ownership preserved");
    char value[5]{};
#ifdef __APPLE__
    require(::getxattr(file.c_str(), name, value, sizeof(value), 0, 0) == 5, "xattr preserved");
    acl = ::acl_get_file(file.c_str(), ACL_TYPE_EXTENDED);
    require(acl != nullptr, "ACL readback");
    aclText = ::acl_to_text(acl, &aclLength);
    require(aclText != nullptr, "ACL readback serialization");
    const std::string aclAfter(aclText, static_cast<std::size_t>(aclLength));
    ::acl_free(aclText);
    ::acl_free(acl);
    require(aclAfter == aclBefore, "ACL preserved");
    require(::chflags(file.c_str(), UF_NODUMP) == 0, "flags fixture");
    current = f::snapshot(file);
    rejects([&] { f::commit(file, current, "wrong\n"); }, "flags discarded");
    require(::chflags(file.c_str(), 0) == 0, "flags reset");
#else
    require(::getxattr(file.c_str(), name, value, sizeof(value)) == 5, "xattr preserved");
#endif
    require(std::string(value, 5) == "value", "xattr bytes");
    current = f::snapshot(file);
    require(::chmod(root.c_str(), 0500) == 0, "parent permissions fixture");
    rejects([&] { f::commit(file, current, "wrong\n"); }, "parent permissions bypassed");
    require(::chmod(root.c_str(), 0700) == 0, "parent permissions restore");
    require(f::snapshot(file).bytes == current.bytes, "failed replacement preserves bytes");
#endif
    no_temporary(root);
    fs::remove_all(root);
    std::cout << "Format storage checks passed\n";
    return 0;
  }
  catch (const std::exception &error)
  {
    std::cerr << error.what() << "\nFixture retained: " << root << '\n';
    return 1;
  }
}
