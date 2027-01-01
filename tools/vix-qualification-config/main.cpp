// Maintainer-only feature projection for isolated qualification workspaces.
// Parsing, validation and serialization remain owned by the existing models.
#include <vix/cli/project/native/TomlParser.hpp>
#include <vix/engine/NativeFeatures.hpp>
#include <vix/engine/NativeWorkspace.hpp>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace native = vix::engine::native;
namespace frontend = vix::cli::project::native;
namespace fs = std::filesystem;

namespace
{
  std::vector<std::string> feature_names(std::string_view text)
  {
    std::vector<std::string> result;
    while (!text.empty())
    {
      const auto comma = text.find(',');
      const auto name = text.substr(0, comma);
      if (name.empty()) throw std::runtime_error("feature selections cannot contain empty names");
      result.emplace_back(name);
      if (comma == text.npos) break;
      text.remove_prefix(comma + 1);
      if (text.empty()) throw std::runtime_error("feature selections cannot end with a comma");
    }
    return result;
  }

  int run(int argc, char **argv)
  {
    if (argc == 2 && std::string_view{argv[1]} == "--help")
    {
      std::cout << "Usage: vix-qualification-config WORKSPACE MEMBER=FEATURE[,FEATURE...]...\n"
                   "Print a validated native manifest for an isolated qualification copy.\n"
                   "Selections replace that member's features; MEMBER= disables them.\n"
                   "Use .=FEATURE for root features. No input files are modified.\n";
      return 0;
    }
    if (argc < 3 || argc > 258)
      throw std::runtime_error("provide a workspace and between 1 and 256 explicit feature selections");
    const std::string_view rootText{argv[1]};
    if (rootText.empty() || rootText.size() > 65536)
      throw std::runtime_error("invalid qualification workspace path");
    const auto root = fs::path{std::u8string{rootText.begin(), rootText.end()}};
    const auto documents = native::read_native_project_documents(root);
    if (!documents.valid())
      throw std::runtime_error(documents.issues.empty() ? "unable to read native workspace" :
          documents.issues.front().fieldPath + ": " + documents.issues.front().message);
    frontend::NativeProject project{documents.value->front().project};
    std::set<std::string> selected;
    for (int index = 2; index < argc; ++index)
    {
      const std::string_view binding{argv[index]};
      const auto equals = binding.find('=');
      if (binding.size() > 65536 || equals == 0 || equals == binding.npos || binding.find('=', equals + 1) != binding.npos)
        throw std::runtime_error("feature selection must be MEMBER=FEATURE[,FEATURE...]");
      const std::string member{binding.substr(0, equals)};
      if (!selected.insert(member).second)
        throw std::runtime_error("duplicate qualification member: " + member);
      const auto document = std::find_if(documents.value->begin(), documents.value->end(),
          [&](const auto &entry) { return entry.member == member; });
      if (document == documents.value->end())
        throw std::runtime_error("unknown qualification member: " + member);
      auto candidate = document->project;
      if (candidate.format != 2)
        throw std::runtime_error(member + ": qualification feature overrides require native manifest format 2");
      candidate.enabledFeatures = feature_names(binding.substr(equals + 1));
      const auto configured = native::configure_native_features(candidate);
      if (!configured.valid())
        throw std::runtime_error(member + ": " + (configured.validation.issues.empty() ?
            "invalid native feature selection" : configured.validation.issues.front().message));
      if (member == ".") project.enabledFeatures = std::move(candidate.enabledFeatures);
      else
      {
        const auto declaration = std::find_if(project.members.begin(), project.members.end(),
            [&](const auto &entry) { return entry.name == member; });
        if (declaration == project.members.end())
          throw std::runtime_error("member has no root workspace declaration: " + member);
        declaration->features = std::move(candidate.enabledFeatures);
      }
    }
    const auto serialized = frontend::serialize_native_manifest(project);
    if (!serialized.valid())
      throw std::runtime_error(serialized.issues.empty() ? "native manifest serialization failed" :
          serialized.issues.front().message);
    std::cout << *serialized.text;
    if (!std::cout) throw std::runtime_error("unable to write qualification manifest");
    return 0;
  }

  int invoke(int argc, char **argv)
  {
    try { return run(argc, argv); }
    catch (const std::exception &error)
    {
      std::cerr << "vix-qualification-config: " << error.what() << '\n';
      return 1;
    }
  }
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
{
  try
  {
    std::vector<std::string> owned;
    for (int index = 0; index < argc; ++index)
    {
      const auto bytes = fs::path{argv[index]}.u8string();
      owned.emplace_back(bytes.begin(), bytes.end());
    }
    std::vector<char *> arguments;
    for (auto &argument : owned) arguments.push_back(argument.data());
    arguments.push_back(nullptr);
    return invoke(argc, arguments.data());
  }
  catch (const std::exception &error)
  {
    std::cerr << "vix-qualification-config: " << error.what() << '\n';
    return 1;
  }
}
#else
int main(int argc, char **argv) { return invoke(argc, argv); }
#endif
