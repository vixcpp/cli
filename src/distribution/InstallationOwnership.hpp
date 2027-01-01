#ifndef VIX_CLI_DISTRIBUTION_INSTALLATION_OWNERSHIP_HPP
#define VIX_CLI_DISTRIBUTION_INSTALLATION_OWNERSHIP_HPP

#include "DistributionTreeComparison.hpp"
#include <vix/cli/util/Utf8.hpp>
#include <vix/engine/detail/PortableOutputPath.hpp>
#include <vix/engine/detail/tomlplusplus/toml.hpp>
#include <charconv>
#include <set>
#include <sstream>

namespace vix::cli::distribution::detail
{
  // Published only from authenticated installation content. This local
  // inventory records deletion ownership, not release authenticity or a
  // successful installation. Removal must reobserve the actual filesystem.
  struct InstallationOwnership
  {
    std::string root;
    std::string version;
    std::string host;
    DistributionArtifactDigest archive;
    DistributionTreeEntries entries;
    bool operator==(const InstallationOwnership &) const = default;
  };
  inline constexpr std::uint64_t maximum_installation_ownership_bytes = 64u * 1024u * 1024u;

  inline bool valid_ownership_identity(std::string_view text, bool windows)
  {
    if (text == "directory") return true;
    if (text.starts_with("link:"))
      return text.size() > 5 && text.size() <= 4101 && util::valid_utf8(text.substr(5)) &&
          text.find('\0') == text.npos;
    if (!text.starts_with("file:")) return false;
    text.remove_prefix(5);
    const auto separator = text.find(':');
    if (separator == text.npos || separator == 0 || separator > 9) return false;
    const auto sizeText = text.substr(0, separator);
    std::uint64_t size = 0;
    const auto parsed = std::from_chars(sizeText.data(), sizeText.data() + sizeText.size(), size);
    if (parsed.ec != std::errc{} || parsed.ptr != sizeText.data() + sizeText.size() ||
        size > 256ull * 1024ull * 1024ull || std::to_string(size) != sizeText) return false;
    text.remove_prefix(separator + 1);
    // InputFingerprintSession emits 64 lowercase hexadecimal SHA-256 digits.
    if (text.size() < 64 || !DistributionArtifactDigest::parse("sha256:" + std::string{text.substr(0, 64)}).valid()) return false;
    text.remove_prefix(64);
    if (windows) return text.empty();
    if (!text.starts_with(":exec:")) return false;
    text.remove_prefix(6);
    unsigned mask = 0;
    const auto mode = std::from_chars(text.data(), text.data() + text.size(), mask);
    constexpr auto executable = static_cast<unsigned>(std::filesystem::perms::owner_exec |
        std::filesystem::perms::group_exec | std::filesystem::perms::others_exec);
    return mode.ec == std::errc{} && mode.ptr == text.data() + text.size() &&
        std::to_string(mask) == text && (mask & ~executable) == 0;
  }

  inline bool valid_installation_ownership(const InstallationOwnership &owned)
  {
    const auto platform = parse_host_platform(owned.host);
    if (!platform.valid() || !DistributionArtifactDigest::parse(owned.archive.value).valid() ||
        owned.root.empty() || owned.root.size() > 4096 || !util::valid_utf8(owned.root) ||
        owned.root.find('\0') != owned.root.npos || owned.version.size() > 128 || !util::valid_utf8(owned.version) ||
        vix::engine::native::detail::portable_output_component_issue(owned.version) ||
        owned.entries.empty() || owned.entries.size() > 100000) return false;
    std::size_t names = 0;
    std::set<std::string> spellings;
    for (const auto &[name, identity] : owned.entries)
    {
      if (name.size() > 4096 || name.size() > 16u * 1024u * 1024u - names ||
          !util::valid_utf8(name) || vix::engine::native::detail::portable_output_path_issue(name) ||
          !valid_ownership_identity(identity, platform.value->operatingSystem == "windows")) return false;
      names += name.size();
      if (identity.starts_with("link:"))
      {
        const auto bytes = identity.size() - 5;
        if (bytes > 16u * 1024u * 1024u - names) return false;
        names += bytes;
      }
      auto folded = name;
      for (auto &byte : folded) if (byte >= 'A' && byte <= 'Z') byte = static_cast<char>(byte - 'A' + 'a');
      if (!spellings.insert(std::move(folded)).second) return false;
      const auto slash = name.rfind('/');
      if (slash != name.npos)
      {
        const auto parent = owned.entries.find(name.substr(0, slash));
        if (parent == owned.entries.end() || parent->second != "directory") return false;
      }
    }
    return true;
  }

  inline Result<std::string> serialize_installation_ownership(const InstallationOwnership &owned)
  {
    if (!valid_installation_ownership(owned))
      return {{}, Error{ErrorCode::invalid_receipt, "installation ownership inventory is invalid or exceeds its bounds"}};
    toml::array entries;
    for (const auto &[path, identity] : owned.entries)
      entries.push_back(toml::array{path, identity});
    toml::table table{{"format", 1}, {"installation-root", owned.root}, {"version", owned.version},
        {"host", owned.host}, {"archive", owned.archive.value}, {"entries", std::move(entries)}};
    std::ostringstream stream; stream << table;
    auto bytes = stream.str();
    if (bytes.size() > maximum_installation_ownership_bytes)
      return {{}, Error{ErrorCode::invalid_receipt, "installation ownership inventory exceeds its byte budget"}};
    return {std::move(bytes), {}};
  }

  inline Result<InstallationOwnership> parse_installation_ownership(const std::string &bytes)
  {
    const auto reject = []() -> Result<InstallationOwnership>
    { return {{}, Error{ErrorCode::invalid_receipt, "installation ownership inventory is invalid or incompatible"}}; };
    if (bytes.size() > maximum_installation_ownership_bytes) return reject();
    try
    {
      const auto table = toml::parse(bytes);
      if (table.size() != 6 || table["format"].value<std::int64_t>() != 1) return reject();
      const auto root = table["installation-root"].value<std::string>();
      const auto version = table["version"].value<std::string>();
      const auto host = table["host"].value<std::string>();
      const auto archive = table["archive"].value<std::string>();
      const auto entries = table["entries"].as_array();
      if (!root || !version || !host || !archive || !entries || entries->size() > 100000) return reject();
      InstallationOwnership result{*root, *version, *host, {*archive}, {}};
      for (const auto &node : *entries)
      {
        const auto pair = node.as_array();
        if (!pair || pair->size() != 2) return reject();
        const auto name = pair->get(0)->value<std::string>();
        const auto identity = pair->get(1)->value<std::string>();
        if (!name || !identity || !result.entries.emplace(*name, *identity).second) return reject();
      }
      if (!valid_installation_ownership(result)) return reject();
      return {std::move(result), {}};
    }
    catch (const toml::parse_error &) { return reject(); }
  }

  struct UninstallationIntent
  {
    std::string root;
    std::string executable;
    std::string receipt;
    std::vector<std::string> versions;
  };
  inline constexpr std::uint64_t maximum_uninstallation_intent_bytes = 1024u * 1024u;
  inline Result<std::string> serialize_uninstallation_intent(const UninstallationIntent &intent)
  {
    const auto receipt = parse_install_receipt(intent.receipt);
    if (intent.root.empty() || intent.root.size() > 4096 || !util::valid_utf8(intent.root) ||
        intent.root.find('\0') != intent.root.npos || intent.executable.empty() || intent.executable.size() > 4096 ||
        !util::valid_utf8(intent.executable) || intent.executable.find('\0') != intent.executable.npos ||
        intent.receipt.size() > maximum_install_receipt_bytes || !receipt.valid() ||
        receipt.value->installKind != InstallKind::managed || receipt.value->installationRoot != intent.root ||
        intent.versions.empty() || intent.versions.size() > 1000)
      return {{}, Error{ErrorCode::invalid_receipt, "uninstallation intent has invalid ownership or exceeds its bounds"}};
    std::set<std::string> unique;
    toml::array versions;
    for (const auto &version : intent.versions)
    {
      if (version.size() > 128 || !util::valid_utf8(version) ||
          vix::engine::native::detail::portable_output_component_issue(version) || !unique.insert(version).second)
        return {{}, Error{ErrorCode::invalid_receipt, "uninstallation intent contains an invalid or duplicate version"}};
      versions.push_back(version);
    }
    toml::table document{{"format", 1}, {"installation-root", intent.root}, {"executable", intent.executable},
        {"receipt", intent.receipt}, {"versions", std::move(versions)}};
    std::ostringstream stream; stream << document;
    auto bytes = stream.str();
    if (bytes.size() > maximum_uninstallation_intent_bytes)
      return {{}, Error{ErrorCode::invalid_receipt, "uninstallation intent exceeds its byte budget"}};
    return {std::move(bytes), {}};
  }
  inline Result<UninstallationIntent> parse_uninstallation_intent(const std::string &bytes)
  {
    const auto reject = []() -> Result<UninstallationIntent>
    { return {{}, Error{ErrorCode::invalid_receipt, "uninstallation intent is invalid or incompatible"}}; };
    if (bytes.size() > maximum_uninstallation_intent_bytes) return reject();
    try
    {
      const auto document = toml::parse(bytes);
      if (document.size() != 5 || document["format"].value<std::int64_t>() != 1) return reject();
      const auto root = document["installation-root"].value<std::string>();
      const auto executable = document["executable"].value<std::string>();
      const auto receipt = document["receipt"].value<std::string>();
      const auto versions = document["versions"].as_array();
      if (!root || !executable || !receipt || !versions || versions->size() > 1000) return reject();
      UninstallationIntent result{*root, *executable, *receipt, {}};
      for (const auto &entry : *versions)
      {
        const auto version = entry.value<std::string>();
        if (!version) return reject();
        result.versions.push_back(*version);
      }
      if (!serialize_uninstallation_intent(result).valid()) return reject();
      return {std::move(result), {}};
    }
    catch (const toml::parse_error &) { return reject(); }
  }
}
#endif
