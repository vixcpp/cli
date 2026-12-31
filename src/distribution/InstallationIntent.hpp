#ifndef VIX_CLI_DISTRIBUTION_INSTALLATION_INTENT_HPP
#define VIX_CLI_DISTRIBUTION_INSTALLATION_INTENT_HPP

#include <vix/cli/distribution/Distribution.hpp>
#include <vix/engine/detail/tomlplusplus/toml.hpp>

#include <sstream>

namespace vix::cli::distribution::detail
{
  // An intent is not an installation receipt or a success witness. It retains
  // the signed candidate across process interruption; recovery must verify its
  // signature again and authenticate/extract its archive before activation.
  struct InstallationIntent
  {
    std::string root;
    std::string executable;
    std::string host;
    std::string channel;
    SignedReleaseManifest candidate;
  };

  inline constexpr std::uint64_t maximum_installation_intent_bytes = 8u * 1024u * 1024u;

  inline Result<std::string> serialize_installation_intent(const InstallationIntent &intent)
  {
    const auto signature = serialize_signature_envelope(intent.candidate.signature);
    if (!signature.valid()) return {{}, signature.error};
    if (intent.root.empty() || intent.root.size() > 4096 || intent.executable.empty() ||
        intent.executable.size() > 4096 || intent.host.empty() || intent.host.size() > 128 ||
        intent.channel.empty() || intent.channel.size() > 128 ||
        intent.candidate.manifestText.size() > 4u * 1024u * 1024u)
      return {{}, Error{ErrorCode::invalid_receipt, "pending installation metadata exceeds its supported bounds"}};
    toml::table table{
        {"format", 1}, {"installation-root", intent.root}, {"exposed-executable", intent.executable},
        {"host", intent.host}, {"channel", intent.channel},
        {"manifest", intent.candidate.manifestText}, {"signature", *signature.value}};
    std::ostringstream output;
    output << table;
    auto bytes = output.str();
    if (bytes.size() > maximum_installation_intent_bytes)
      return {{}, Error{ErrorCode::invalid_receipt, "pending installation metadata exceeds its supported bounds"}};
    return {std::move(bytes), {}};
  }

  inline Result<InstallationIntent> parse_installation_intent(const std::string &bytes)
  {
    const auto reject = []() -> Result<InstallationIntent>
    { return {{}, Error{ErrorCode::invalid_receipt, "pending installation metadata is invalid or incompatible"}}; };
    if (bytes.size() > maximum_installation_intent_bytes) return reject();
    try
    {
      const auto table = toml::parse(bytes);
      if (table.size() != 7 || table["format"].value<std::int64_t>() != 1) return reject();
      const auto root = table["installation-root"].value<std::string>();
      const auto executable = table["exposed-executable"].value<std::string>();
      const auto host = table["host"].value<std::string>();
      const auto channel = table["channel"].value<std::string>();
      const auto manifest = table["manifest"].value<std::string>();
      const auto envelope = table["signature"].value<std::string>();
      if (!root || !executable || !host || !channel || !manifest || !envelope || envelope->size() > 16384)
        return reject();
      const auto signature = parse_signature_envelope(*envelope);
      if (!signature.valid()) return reject();
      InstallationIntent result{*root, *executable, *host, *channel, {*manifest, *signature.value}};
      if (!serialize_installation_intent(result).valid()) return reject();
      return {std::move(result), {}};
    }
    catch (const toml::parse_error &)
    { return reject(); }
  }
}

#endif
