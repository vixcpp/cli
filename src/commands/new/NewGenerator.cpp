#include <vix/cli/commands/new/NewGenerator.hpp>
#include <vix/cli/commands/new/Creation.hpp>
#include <vix/cli/project/native/TomlParser.hpp>
#include <stdexcept>
#include <algorithm>
#include <cctype>

namespace vix::commands::new_cmd::generator
{
  namespace
  {
    std::string manifest(const std::string &name, bool executable)
    {
      using namespace vix::cli::project::native;
      NativeProject project;
      project.name = name;
      project.cxxStandard = CxxStandard::cxx20;
      if (executable && (name.empty() || name.front() == '-' ||
                         !std::all_of(name.begin(), name.end(),
                                      [](unsigned char c) {
                                        return std::isalnum(c) || c == '_' || c == '.' ||
                                               c == '+' || c == '-';
                                      })))
        throw std::runtime_error(
            "Destination basename cannot be used as a native executable target name");
      if (executable && (name == "all" || name == "clean" || name == "help" || name == "install"))
        throw std::runtime_error("Destination basename is reserved by the native build backend");
      if (executable)
      {
        NativeTarget target;
        target.name = name;
        target.kind = TargetKind::executable;
        target.sources = {"src/main.cpp"};
        project.targets.push_back(target);
      }
      const auto serialized = serialize_native_manifest(project);
      if (!serialized.valid())
        throw std::runtime_error(serialized.issues.empty() ? "Invalid project identity"
                                                           : serialized.issues.front().message);
      std::string text = "# Native Vix project.\n"
                         "# Documentation: https://vixcpp.com/docs/toolchain/\n\n" + *serialized.text;
      if (!executable)
        text += "\n# Declare targets explicitly; existing files are left unchanged.\n"
                "# Replace targets = [] above with the adapted example below:\n"
                "#\n"
                "# [[targets]]\n"
                "# name = \"app\"\n"
                "# kind = \"executable\"\n"
                "# sources = [\"path/to/main.cpp\"]\n";
      return text;
    }
  } // namespace
  bool generate_native_project(const fs::path &projectDir, const std::string &projectName,
                               std::string &diagnostic)
  {
    try
    {
      const auto text = manifest(projectName, true);
      Creation creation(projectDir, true);
      if (!creation.empty())
        throw std::runtime_error("Destination is not empty; use vix init inside the existing directory to adopt it without moving files");
      creation.write("vix.toml", text);
      creation.directory("src");
      creation.write("main.cpp", "#include <vix/Print.hpp>\n\nint main()\n{\n  vix::print(\"Hello, "
                                 "world!\");\n  return 0;\n}\n");
      creation.finish();
      return true;
    }
    catch (const std::exception &error)
    {
      diagnostic = error.what();
      return false;
    }
  }
  bool initialize_native_project(const fs::path &root, std::string &diagnostic)
  {
    try
    {
      const auto text = manifest(root.filename().string(), false);
      Creation creation(root, false);
      if (creation.exists("vix.toml"))
        throw std::runtime_error("This directory already contains vix.toml");
      if (creation.exists("CMakeLists.txt"))
        throw std::runtime_error(
            "CMake project authority already exists; initialization would be ambiguous");
      creation.write("vix.toml", text);
      if (creation.exists("CMakeLists.txt"))
        throw std::runtime_error("CMake authority appeared during initialization");
      creation.finish();
      return true;
    }
    catch (const std::exception &error)
    {
      diagnostic = error.what();
      return false;
    }
  }
} // namespace vix::commands::new_cmd::generator
