#include <vix/cli/project/native/TomlParser.hpp>

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>

using namespace vix::cli::project::native;

namespace
{
  template <typename T>
  bool has_error(const ParseResult<T> &result, ParseErrorCode code, std::string_view path = {})
  {
    for (const auto &entry : result.issues)
      if (entry.code == code && (path.empty() || entry.fieldPath == path)) return true;
    return false;
  }

  constexpr std::string_view minimal = R"toml(format = 1
[project]
name = "demo"
[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]
)toml";

  constexpr std::string_view goodLock = R"toml(format = 1
root-requirements-digest = "sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
[[roots]]
alias = "fmt"
declared = { source = "registry", registry = "vix", publisher = "fmtlib", name = "fmt", compatible = "11.0.0" }
node = "sha256:bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
[[nodes]]
id = "sha256:bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
source = "registry"
registry = "vix"
publisher = "fmtlib"
name = "fmt"
version = "11.1.2"
digest = "sha256:cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"
)toml";

  std::string lock_with_declared(std::string_view declared)
  {
    return "format=1\nroot-requirements-digest='sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'\n"
      "[[roots]]\nalias='pkg'\ndeclared={" + std::string{declared} + "}\nnode='node'\n"
      "[[nodes]]\nid='node'\nsource='git'\nrepository='https://example.invalid/r'\n"
      "commit='0123456789abcdef0123456789abcdef01234567'\n"
      "digest='sha256:cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc'\n";
  }

  void manifest_tests()
  {
    const auto parsed = parse_native_manifest_text(minimal);
    assert(parsed.valid());
    assert(validate_native_project(*parsed.value).valid());

    const auto complete = parse_native_manifest_text(R"toml(format = 1
[project]
name = "demo"
cxx-standard = "c++23"
[[packages]]
alias = "fmt"
source = "registry"
registry = "vix"
publisher = "fmtlib"
name = "fmt"
requirement = { exact = "1.2.3-beta.2" }
[[packages]]
alias = "proto"
source = "git"
repository = "https://example.invalid/proto.git"
revision = { branch = "main" }
[[targets]]
name = "core"
kind = "static"
sources = ["core.cpp"]
[targets.includes]
public = ["include"]
[targets.uses]
private = []
[targets.definitions]
public = ["API_VERSION=3"]
[[targets.package-uses]]
package = "fmt"
target = "fmt"
visibility = "public"
[[targets]]
name = "shared"
kind = "shared"
sources = ["shared.cpp"]
[[targets]]
name = "api"
kind = "interface"
[targets.includes]
interface = ["include"]
[[tests]]
name = "repeated"
target = "app"
[[tests]]
name = "repeated"
target = "app"
)toml");
    assert(complete.valid() && complete.value->targets.size() == 3);
    assert(complete.value->tests.size() == 2 && complete.value->packages.size() == 2);

    const auto sdk = parse_native_manifest_text(R"toml(format = 1
[project]
name = "sdk-consumer"
[[targets]]
name = "transport"
kind = "static"
sources = ["transport.cpp"]
[targets.sdk]
public = ["Network"]
private = ["Files"]
[[targets]]
name = "api"
kind = "interface"
[targets.sdk]
public = ["HTTP"]
)toml");
    assert(sdk.valid() && sdk.value && validate_native_project(*sdk.value).valid());
    assert(sdk.value->targets.front().sdkRequirements.size() == 2);
    const auto sdkRoundTrip = serialize_native_manifest(*sdk.value);
    assert(sdkRoundTrip.valid() && sdkRoundTrip.text);
    const auto sdkReparsed = parse_native_manifest_text(*sdkRoundTrip.text);
    assert(sdkReparsed.valid() && sdkReparsed.value &&
           sdkReparsed.value->targets.front().sdkRequirements.size() == 2);
    auto invalidSdk = *sdk.value;
    invalidSdk.targets.front().sdkRequirements.push_back({UsageVisibility::private_, "Network"});
    assert(!validate_native_project(invalidSdk).valid());
    invalidSdk = *sdk.value;
    invalidSdk.targets.back().sdkRequirements.push_back({UsageVisibility::private_, "Files"});
    assert(!validate_native_project(invalidSdk).valid());
    assert(has_error(parse_native_manifest_text(R"toml(format=1
[project]
name="x"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[targets.sdk]
interface=["Network"]
)toml"), ParseErrorCode::unknown_field));

    assert(has_error(parse_native_manifest_text("[project]\nname='x'"), ParseErrorCode::missing_field, "format"));
    assert(has_error(parse_native_manifest_text("format=3\n[project]\nname='x'"), ParseErrorCode::unsupported_format));
    assert(has_error(parse_native_manifest_text("format='1'\n[project]\nname='x'"), ParseErrorCode::wrong_type));
    assert(has_error(parse_native_manifest_text("format=1.0\n[project]\nname='x'"), ParseErrorCode::wrong_type));
    assert(has_error(parse_native_manifest_text("format=1\n[project]\nname='x'\nextra=1"), ParseErrorCode::unknown_field, "project.extra"));
    assert(has_error(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\nextra=1"), ParseErrorCode::unknown_field, "targets[0].extra"));
    assert(has_error(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[targets]]\nname='app'\nkind='exe'"), ParseErrorCode::invalid_value, "targets[0].kind"));
    assert(has_error(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[targets]]\nname='app'\nkind='executable'\nsources='main.cpp'"), ParseErrorCode::wrong_type));
    assert(has_error(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n[targets.includes]\nextra=[]"), ParseErrorCode::unknown_field));
    assert(has_error(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[targets]]\nname='app'\nkind='executable'\nsources=['main.cpp']\n[[targets.package-uses]]\npackage='x'\ntarget='x'\nvisibility='bogus'"), ParseErrorCode::invalid_value));

    for (const auto mode : {"exact", "compatible"})
    {
      auto declaration = "alias='fmt'\nsource='registry'\nregistry='vix'\npublisher='fmtlib'\nname='fmt'\nrequirement={" + std::string(mode) + "='1.2.3'}";
      assert(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[packages]]\n" + declaration + "\n[[targets]]\nname='a'\nkind='executable'\nsources=['a.cpp']").valid());
    }
    for (const auto mode : {"commit", "tag", "branch"})
      assert(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[packages]]\nalias='proto'\nsource='git'\nrepository='https://example.invalid/r'\nrevision={" + std::string(mode) + "='rev'}\n[[targets]]\nname='a'\nkind='executable'\nsources=['a.cpp']").valid());
    assert(has_error(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[packages]]\nalias='fmt'\nsource='registry'\nregistry='vix'\npublisher='fmtlib'\nname='fmt'\nrequirement={}\n[[targets]]\nname='a'\nkind='executable'\nsources=['a.cpp']"), ParseErrorCode::invalid_discriminated_shape));
    assert(has_error(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[packages]]\nalias='fmt'\nsource='registry'\nregistry='vix'\npublisher='fmtlib'\nname='fmt'\nrequirement={exact='1.2.3',compatible='1.2.3'}\n[[targets]]\nname='a'\nkind='executable'\nsources=['a.cpp']"), ParseErrorCode::invalid_discriminated_shape));
    assert(has_error(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[packages]]\nalias='git'\nsource='git'\nrepository='r'\nregistry='vix'\nrevision={tag='v1'}\n[[targets]]\nname='a'\nkind='executable'\nsources=['a.cpp']"), ParseErrorCode::unknown_field));
    assert(has_error(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[packages]]\nalias='git'\nsource='git'\nrepository='r'\n[[targets]]\nname='a'\nkind='executable'\nsources=['a.cpp']"), ParseErrorCode::missing_field));
    assert(has_error(parse_native_manifest_text("format=1\n[project]\nname='x'\n[[packages]]\nalias='fmt'\nsource='registry'\nregistry='vix'\npublisher='fmtlib'\nname='fmt'\nrevision={tag='v1'}\nrequirement={exact='1.2.3'}\n[[targets]]\nname='a'\nkind='executable'\nsources=['a.cpp']"), ParseErrorCode::unknown_field));
  }

  void contract_tests()
  {
    const auto native = parse_package_contract_text(R"toml(format = 1
[package]
source = "registry"
registry = "vix"
publisher = "example"
name = "netkit"
version = "1.2.0"
[integration]
type = "native-vix"
include-roots = ["include"]
[[exports]]
name = "core"
project-target = "internal-core"
)toml");
    assert(native.valid() && validate_package_contract(*native.value).valid());
    const auto invalidExport = parse_package_contract_text(R"toml(format = 1
[package]
source = "git"
[integration]
type = "native-vix"
include-roots = []
[[exports]]
name = "gtest_main"
project-target = "gtest_main"
)toml", "Git vix.package.toml");
    assert(!invalidExport.valid() && invalidExport.issues.size() == 1);
    assert(invalidExport.issues.front().code == ParseErrorCode::invalid_value &&
      invalidExport.issues.front().fieldPath == "exports[0].name" &&
      invalidExport.issues.front().location &&
      invalidExport.issues.front().location->line == 8);
    assert(parse_package_contract_text("format=1\n[package]\nsource='git'\n[integration]\ntype='native-vix'\ninclude-roots=[]\n[[exports]]\nname='api'\nproject-target='api'").valid());
    assert(parse_package_contract_text("format=1\n[package]\nsource='registry'\nregistry='vix'\npublisher='example'\nname='fmt'\nversion='1.0.0'\n[integration]\ntype='cmake-config'\nconfig-name='fmt'\n[[exports]]\nname='fmt'\ncmake-target='fmt::fmt'").valid());
    assert(parse_package_contract_text("format=1\n[package]\nsource='git'\n[[packages]]\nalias='tls'\nsource='registry'\nregistry='vix'\npublisher='example'\nname='tls'\nrequirement={compatible='2.0.0'}\n[integration]\ntype='native-vix'\ninclude-roots=[]\n[[exports]]\nname='api'\nproject-target='api'").valid());
    assert(has_error(parse_package_contract_text("format=1\n[package]\nsource='git'\nrepository='https://example.invalid/r'\n[integration]\ntype='native-vix'\ninclude-roots=[]\n[[exports]]\nname='api'\nproject-target='api'"), ParseErrorCode::unknown_field));
    assert(has_error(parse_package_contract_text("format=1\nextra=1\n[package]\nsource='git'\n[integration]\ntype='native-vix'\ninclude-roots=[]\n[[exports]]\nname='api'\nproject-target='api'"), ParseErrorCode::unknown_field));
    assert(has_error(parse_package_contract_text("format=1\n[package]\nsource='registry'\nregistry='vix'\npublisher='example'\nname='fmt'\n[integration]\ntype='native-vix'\ninclude-roots=[]\n[[exports]]\nname='fmt'\nproject-target='fmt'"), ParseErrorCode::missing_field));
    assert(has_error(parse_package_contract_text("format=1\n[package]\nsource='git'\n[integration]\ntype='cmake-config'\ninclude-roots=[]\nconfig-name='fmt'\n[[exports]]\nname='fmt'\ncmake-target='fmt::fmt'"), ParseErrorCode::unknown_field));
    assert(has_error(parse_package_contract_text("format=1\n[package]\nsource='git'\n[integration]\ntype='cmake-config'\n[[exports]]\nname='fmt'\ncmake-target='fmt::fmt'"), ParseErrorCode::missing_field));
    assert(has_error(parse_package_contract_text("format=1\n[package]\nsource='git'\n[integration]\ntype='native-vix'\ninclude-roots=[]\n[[exports]]\nname='fmt'\ncmake-target='fmt::fmt'"), ParseErrorCode::unknown_field));
    assert(has_error(parse_package_contract_text("format=1\n[package]\nsource='git'\n[integration]\ntype='cmake-config'\nconfig-name='fmt'\n[[exports]]\nname='fmt'\nproject-target='fmt'"), ParseErrorCode::unknown_field));
  }

  void lock_tests()
  {
    assert(parse_lockfile_text(goodLock).valid());
    assert(parse_lockfile_text(lock_with_declared("source='registry',registry='vix',publisher='fmtlib',name='fmt',compatible='11.0.0'")).valid());
    assert(parse_lockfile_text(lock_with_declared("source='git',repository='https://example.invalid/r',tag='v1.0.0'")).valid());
    assert(has_error(parse_lockfile_text(lock_with_declared("source='registry',registry='vix',publisher='fmtlib',name='fmt',compatible='11.0.0',typo='x'")), ParseErrorCode::unknown_field));
    assert(has_error(parse_lockfile_text(lock_with_declared("source='git',repository='https://example.invalid/r',tag='v1.0.0',typo='x'")), ParseErrorCode::unknown_field));
    assert(has_error(parse_lockfile_text(lock_with_declared("source='registry',registry='vix',publisher='fmtlib',name='fmt',exact='11.0.0',compatible='11.0.0'")), ParseErrorCode::invalid_discriminated_shape));
    assert(has_error(parse_lockfile_text(lock_with_declared("source='git',repository='https://example.invalid/r',tag='v1',branch='main'")), ParseErrorCode::invalid_discriminated_shape));
    assert(has_error(parse_lockfile_text(lock_with_declared("source='registry',registry='vix',publisher='fmtlib',name='fmt'")), ParseErrorCode::invalid_discriminated_shape));
    assert(has_error(parse_lockfile_text(lock_with_declared("source='git',repository='https://example.invalid/r'")), ParseErrorCode::invalid_discriminated_shape));
    assert(parse_lockfile_text(R"toml(format = 1
root-requirements-digest = "sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
[[roots]]
alias = "proto"
declared = { source = "git", repository = "https://example.invalid/r", tag = "v1.0.0" }
node = "git-node"
[[nodes]]
id = "git-node"
source = "git"
repository = "https://example.invalid/r"
commit = "0123456789abcdef0123456789abcdef01234567"
digest = "sha256:cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"
)toml").valid());
    const auto misplaced = parse_lockfile_text("format=1\n[[roots]]\nalias='fmt'\nroot-requirements-digest='sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'\ndeclared={}\nnode='x'\n[[nodes]]\nid='x'\nsource='git'\nrepository='r'\ncommit='0123456789abcdef0123456789abcdef01234567'\ndigest='sha256:cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc'");
    assert(has_error(misplaced, ParseErrorCode::unknown_field, "roots[0].root-requirements-digest"));
    assert(has_error(parse_lockfile_text("format=1\nroots=[]\nnodes=[]"), ParseErrorCode::missing_field, "root-requirements-digest"));
    assert(has_error(parse_lockfile_text("format=1\nroot-requirements-digest=1\nroots=[]\nnodes=[]"), ParseErrorCode::wrong_type));
    assert(has_error(parse_lockfile_text("format=1\nroot-requirements-digest='sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'\nroots=[]\nnodes=[]\nextra=1"), ParseErrorCode::unknown_field));
    assert(has_error(parse_lockfile_text("format=1\nroot-requirements-digest='sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'\nroots=[]\n[[nodes]]\nid='x'\nsource='git'\nrepository='r'\ncommit='0123456789abcdef0123456789abcdef01234567'\ntag='v1'\ndigest='sha256:cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc'"), ParseErrorCode::unknown_field));
    assert(has_error(parse_lockfile_text("format=1\nroot-requirements-digest='sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'\nroots=[]\nnodes=[]\ndependencies=[]"), ParseErrorCode::unknown_field));
    const auto emptyEdges = parse_lockfile_text("format=1\nroot-requirements-digest='sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa'\nroots=[]\n[[nodes]]\nid='x'\nsource='git'\nrepository='r'\ncommit='0123456789abcdef0123456789abcdef01234567'\ndigest='sha256:cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc'\ndependencies=[]");
    assert(has_error(emptyEdges, ParseErrorCode::invalid_discriminated_shape));

    const auto nested = parse_lockfile_text(R"toml(format = 1
root-requirements-digest = "sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
roots = []
[[nodes]]
id = "a"
source = "git"
repository = "https://example.invalid/a"
commit = "0123456789abcdef0123456789abcdef01234567"
digest = "sha256:cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"
[[nodes.dependencies]]
alias = "b"
node = "b"
[[nodes]]
id = "b"
source = "git"
repository = "https://example.invalid/b"
commit = "1123456789abcdef0123456789abcdef01234567"
digest = "sha256:dddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddddd"
)toml");
    assert(nested.valid());
    assert(std::get<GitLockNode>(nested.value->nodes[0]).dependencies.size() == 1);
    assert(std::get<GitLockNode>(nested.value->nodes[1]).dependencies.empty());
    const auto sharedNode = parse_lockfile_text(R"toml(format = 1
root-requirements-digest = "sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
[[roots]]
alias = "first"
declared = { source = "git", repository = "https://example.invalid/r", tag = "v1" }
node = "one"
[[roots]]
alias = "second"
declared = { source = "git", repository = "https://example.invalid/r", tag = "v1" }
node = "one"
[[nodes]]
id = "one"
source = "git"
repository = "https://example.invalid/r"
commit = "0123456789abcdef0123456789abcdef01234567"
digest = "sha256:cccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccccc"
)toml");
    assert(sharedNode.valid() && sharedNode.value->roots.size() == 2 && sharedNode.value->nodes.size() == 1);
  }

  void location_tests()
  {
    const auto syntax = parse_native_manifest_text("format=1\n[project\nname='x'", "bad.toml");
    assert(has_error(syntax, ParseErrorCode::toml_syntax_error));
    assert(syntax.issues.front().location && syntax.issues.front().location->line && syntax.issues.front().location->column);
    const auto unknown = parse_native_manifest_text("format=1\n[project]\nname='x'\nextra=1", "unknown.toml");
    assert(has_error(unknown, ParseErrorCode::unknown_field, "project.extra"));
    assert(unknown.issues.front().location && unknown.issues.front().location->source == "unknown.toml");
    const auto wrongType = parse_native_manifest_text("format=1\n[project]\nname=7", "type.toml");
    assert(has_error(wrongType, ParseErrorCode::wrong_type, "project.name"));
    assert(wrongType.issues.front().location && wrongType.issues.front().location->line);
  }

  void native_manifest_mutation_tests()
  {
    auto parsed = parse_native_manifest_text(R"toml(format = 1
[project]
name = "writer-check"
cxx-standard = "c++23"
[[targets]]
name = "core"
kind = "static"
sources = ["src/core.cpp"]
[targets.includes]
public = ["include"]
[targets.definitions]
public = ["CORE_API=1"]
[[targets]]
name = "core-test"
kind = "executable"
sources = ["tests/core_test.cpp"]
[[tests]]
name = "core-test"
target = "core-test"
)toml");
    assert(parsed.valid() && parsed.value);

    const auto first = serialize_native_manifest(*parsed.value);
    if (!first.valid() || !first.text)
      for (const auto &issue : first.issues)
        std::cerr << to_string(issue.code) << " [" << issue.subject << "]: " << issue.message << '\n';
    assert(first.valid() && first.text);
    const auto reparsed = parse_native_manifest_text(*first.text);
    assert(reparsed.valid() && reparsed.value);
    const auto second = serialize_native_manifest(*reparsed.value);
    assert(second.valid() && second.text && *first.text == *second.text);
    assert(reparsed.value->name == parsed.value->name);
    assert(reparsed.value->cxxStandard == parsed.value->cxxStandard);
    assert(reparsed.value->targets.size() == 2 && reparsed.value->tests.size() == 1);
    assert(reparsed.value->targets.front().sources == parsed.value->targets.front().sources);
    assert(reparsed.value->targets.front().includes.size() == 1);
    assert(reparsed.value->targets.front().definitions.size() == 1);

    NativeProject project = *parsed.value;
    PackageRequirement registry{"fmt", RegistryRequirement{{"vix", "fmtlib", "fmt"},
      CompatibleVersion{Version{10, 0, 0, std::nullopt}}}};
    assert(add_root_package_requirement(project, registry).valid());
    assert(project.packages.size() == 1);
    assert(!add_root_package_requirement(project, registry).valid());
    PackageRequirement invalidRequirement{"", RegistryRequirement{{"vix", "fmtlib", "bad"},
      ExactVersion{Version{1, 0, 0, std::nullopt}}}};
    assert(!add_root_package_requirement(project, invalidRequirement).valid());
    assert(project.packages.size() == 1);
    PackageRequirement git{"proto", GitRequirement{"https://example.invalid/proto.git", true,
      TagRevision{"v1.2.0"}}};
    assert(add_root_package_requirement(project, git).valid());
    assert(project.packages.size() == 2);
    const auto mixed = serialize_native_manifest(project);
    assert(mixed.valid() && mixed.text);
    const auto mixedParsed = parse_native_manifest_text(*mixed.text);
    assert(mixedParsed.valid() && mixedParsed.value && mixedParsed.value->packages.size() == 2);
    assert(std::holds_alternative<RegistryRequirement>(mixedParsed.value->packages[0].source));
    assert(std::holds_alternative<GitRequirement>(mixedParsed.value->packages[1].source));

    PackageRequirement replacement{"fmt", RegistryRequirement{{"vix", "fmtlib", "fmt"},
      ExactVersion{Version{10, 1, 0, std::nullopt}}}};
    assert(replace_root_package_requirement(project, "fmt", replacement).valid());
    assert(std::get<ExactVersion>(std::get<RegistryRequirement>(project.packages.front().source).version).version ==
      (Version{10, 1, 0, std::nullopt}));
    assert(remove_root_package_requirement(project, "proto").valid());
    assert(remove_root_package_requirement(project, "fmt").valid());
    assert(project.packages.empty());
    assert(!remove_root_package_requirement(project, "missing").valid());
    assert(project.targets.size() == 2 && project.tests.size() == 1);

    NativeProject invalid = *parsed.value;
    invalid.format = 9;
    const auto invalidSerialized = serialize_native_manifest(invalid);
    assert(!invalidSerialized.valid());

    std::filesystem::path root;
    std::error_code error;
    for (unsigned attempt = 0; attempt < 100 && root.empty(); ++attempt)
    {
      const auto candidate = std::filesystem::temp_directory_path() / ("vix-native-manifest-writer-test-" +
          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(attempt));
      if (std::filesystem::create_directory(candidate, error)) root = candidate;
      else assert(!error || error == std::errc::file_exists);
    }
    assert(!root.empty());
    const auto path = root / "vix.toml";
    { std::ofstream sentinel(path, std::ios::binary); sentinel << "old-content\n"; }
    const auto rejected = write_native_manifest_atomic(path, invalid);
    assert(!rejected.valid());
    { std::ifstream existing(path, std::ios::binary); const std::string bytes{std::istreambuf_iterator<char>{existing}, {}};
      assert(bytes == "old-content\n"); }
    const auto written = write_native_manifest_atomic(path, *parsed.value);
    assert(written.valid());
    const auto disk = parse_native_manifest_file(path);
    assert(disk.valid() && disk.value && disk.value->name == parsed.value->name);
    std::filesystem::remove_all(root, error);
  }
}

int main()
{
  const auto cProject = parse_native_manifest_text(R"(format=2
[project]
name="c-round-trip"
c-standard="c17"
[[targets]]
name="core"
kind="static"
language="c"
c-standard="c11"
sources=["core.data"]
)");
  assert(cProject.valid());
  const auto cSerialized = serialize_native_manifest(*cProject.value);
  assert(cSerialized.valid());
  const auto cRoundTrip = parse_native_manifest_text(*cSerialized.text);
  assert(cRoundTrip.valid() && cRoundTrip.value->format == 2);
  assert(cRoundTrip.value->cStandard == CStandard::c17);
  assert(cRoundTrip.value->targets[0].cStandard == CStandard::c11);
  assert(cRoundTrip.value->targets[0].language == NativeLanguage::c);
  const auto workspace = parse_native_manifest_text(R"(format=2
[project]
name="workspace-round-trip"
[[workspace.members]]
name="core"
path="modules/core"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[targets.local-uses]]
member="core"
target="core"
visibility="private"
)");
  assert(workspace.valid());
  const auto workspaceSerialized = serialize_native_manifest(*workspace.value);
  assert(workspaceSerialized.valid());
  const auto workspaceRoundTrip = parse_native_manifest_text(*workspaceSerialized.text);
  assert(workspaceRoundTrip.valid());
  assert(workspaceRoundTrip.value->members.size() == 1);
  assert(workspaceRoundTrip.value->members.front().path == "modules/core");
  assert(workspaceRoundTrip.value->targets.front().localUses.size() == 1);
  assert(workspaceRoundTrip.value->targets.front().localUses.front().member == "core");
  NativeProject naming;
  naming.format = 2; naming.name = "artifact-naming";
  NativeTarget namedTarget; namedTarget.name = "internal"; namedTarget.kind = TargetKind::shared_library;
  namedTarget.sources = {"library.cpp"}; namedTarget.outputName = "public-api"; namedTarget.libraryPrefix = "";
  namedTarget.sharedVersion = vix::engine::native::NativeSharedVersion{"1.2.3", "1"}; naming.targets.push_back(namedTarget);
  const auto namedText = serialize_native_manifest(naming);
  assert(namedText.valid());
  const auto namedParsed = parse_native_manifest_text(*namedText.text);
  assert(namedParsed.valid() && namedParsed.value->targets.front().outputName == "public-api");
  assert(namedParsed.value->targets.front().libraryPrefix == "");
  assert(namedParsed.value->targets.front().sharedVersion->version == "1.2.3");
  assert(namedParsed.value->targets.front().sharedVersion->abi == "1");
  assert(serialize_native_manifest(*namedParsed.value).text == namedText.text);
  naming.targets.front().outputName.reset(); naming.targets.front().libraryPrefix.reset(); naming.targets.front().sharedVersion.reset();
  naming.targets.front().sources.clear(); naming.targets.front().artifact = "vendor/library.data";
  naming.targets.front().runtime = vix::engine::native::NativeImportedRuntime{"libpublic.so.1", {"libc.so.6"}};
  const auto importedText = serialize_native_manifest(naming); assert(importedText.valid());
  const auto importedParsed = parse_native_manifest_text(*importedText.text); assert(importedParsed.valid());
  assert(importedParsed.value->targets.front().runtime->name == "libpublic.so.1");
  assert(importedParsed.value->targets.front().runtime->system == std::vector<std::string>{"libc.so.6"});
  assert(importedParsed.value->targets.front().artifact == "vendor/library.data");
  assert(serialize_native_manifest(*importedParsed.value).text == importedText.text);
  naming.targets.front().artifact = "vendor/provider.lib";
  naming.targets.front().runtime = vix::engine::native::NativeImportedRuntime{"provider.dll", {}, "vendor/provider.dll"};
  const auto windowsImportText = serialize_native_manifest(naming); assert(windowsImportText.valid());
  const auto windowsImportParsed = parse_native_manifest_text(*windowsImportText.text); assert(windowsImportParsed.valid());
  assert(windowsImportParsed.value->targets.front().runtime->file == "vendor/provider.dll");
  assert(serialize_native_manifest(*windowsImportParsed.value).text == windowsImportText.text);
  naming.targets.front().artifact = "vendor/library.data";
  naming.targets.front().kind = TargetKind::static_library; naming.targets.front().runtime.reset();
  const auto staticText = serialize_native_manifest(naming); assert(staticText.valid());
  const auto staticParsed = parse_native_manifest_text(*staticText.text); assert(staticParsed.valid());
  assert(staticParsed.value->targets.front().artifact == "vendor/library.data");
  assert(serialize_native_manifest(*staticParsed.value).text == staticText.text);
  const auto workspaceSecond = serialize_native_manifest(*workspaceRoundTrip.value);
  assert(workspaceSecond.valid() && workspaceSecond.text == workspaceSerialized.text);
  auto testProject = *workspaceRoundTrip.value;
  testProject.tests = {{"literal", "app", {"", "with space", "semi;colon", "$<CONFIG>", "\nleading",
      "\n\nleading", "trailing\n", "\r\nleading", "\ttab", "'''", "\"\"\"", "\\", "\xc3\xa9"},
      {{"VIX_TEST_EMPTY", ""}, {"VIX_TEST_VALUE", "\nliteral;$<CONFIG>"}}}};
  testProject.tests.front().timeout = std::chrono::milliseconds{1500};
  testProject.tests.front().expectedExitCode = 17;
  testProject.tests.front().runner = {"runner with spaces", "literal;$<CONFIG>", ""};
  testProject.tests.front().artifactArguments = {{2, "app"}, {0, "app"}};
  testProject.targets.front().systemRequirements = {{UsageVisibility::private_, SystemRequirementKind::threads},
      {UsageVisibility::private_, SystemRequirementKind::math}, {UsageVisibility::private_, SystemRequirementKind::apple_framework, "Foundation"}};
  NativeCompileOptions compileOptions;
  compileOptions.exceptions = false; compileOptions.rtti = true; compileOptions.pic = false;
  compileOptions.msvcRuntime = vix::engine::native::NativeMsvcRuntime::static_debug;
  compileOptions.warnings = NativeWarningMode::strict; compileOptions.warningsAsErrors = false; compileOptions.assertions = true;
  testProject.targets.front().compileRequirements = {{UsageVisibility::private_, compileOptions}};
  testProject.targets.front().configuredHeaders = {{UsageVisibility::private_, "config.in", "public/config.hpp",
      {{"VALUE", "literal;$<CONFIG> @OTHER@\r\n\"quoted\""}}}};
  testProject.targets.front().sourceGroups = {{{"platform.cpp"}, {NativeOperatingSystem::windows}, {NativeArchitecture::aarch64}}};
  vix::engine::native::NativePlatformRequirements platformRequirements;
  platformRequirements.operatingSystems = {NativeOperatingSystem::windows};
  platformRequirements.architectures = {NativeArchitecture::aarch64};
  platformRequirements.includes = {{UsageVisibility::private_, {"platform include"}}};
  platformRequirements.definitions = {{UsageVisibility::private_, {"_WIN32_WINNT=0x0600"}}};
  platformRequirements.systemRequirements = {{UsageVisibility::private_, SystemRequirementKind::windows_sockets},
      {UsageVisibility::private_, SystemRequirementKind::windows_crypto}, {UsageVisibility::private_, SystemRequirementKind::windows_advapi}};
  platformRequirements.compileRequirements = {{UsageVisibility::private_, compileOptions}};
  testProject.targets.front().platformRequirements = {platformRequirements};
  testProject.targets.front().pathDefinitions = {
      {UsageVisibility::private_, "SOURCE_PATH", "", ".", ""},
      {UsageVisibility::private_, "COMPILER_PATH", "", "", "c++"},
      {UsageVisibility::private_, "HELPER_PATH", "app", "", ""}};
  testProject.features = {{"network", {}, {"offline"}}, {"offline", {}, {}}};
  testProject.enabledFeatures = {"network"};
  testProject.targets.front().requiresFeatures = {"network"};
  testProject.targets.front().featureUses = {{UsageVisibility::private_, "app", {"offline"}}};
  testProject.members = {{"lib", "lib", std::vector<std::string>{"child-feature"}, {"network"}}};
  testProject.targets.front().localUses = {{UsageVisibility::private_, "lib", "optional", {"network"}}};
  const auto testSerialized = serialize_native_manifest(testProject);
  assert(testSerialized.valid());
  const auto testRoundTrip = parse_native_manifest_text(*testSerialized.text);
  assert(testRoundTrip.valid());
  if (testRoundTrip.value->tests.front().arguments != testProject.tests.front().arguments)
    std::cerr << "Test argument round trip changed literal data:\n" << *testSerialized.text;
  assert(testRoundTrip.value->tests.front().arguments == testProject.tests.front().arguments);
  assert(testRoundTrip.value->tests.front().environment == testProject.tests.front().environment);
  assert(testRoundTrip.value->tests.front().timeout == testProject.tests.front().timeout);
  assert(testRoundTrip.value->tests.front().expectedExitCode == 17);
  assert(testRoundTrip.value->tests.front().runner == testProject.tests.front().runner);
  assert(testRoundTrip.value->tests.front().artifactArguments.size() == 2);
  assert(testRoundTrip.value->tests.front().artifactArguments[0].position == 2 &&
      testRoundTrip.value->tests.front().artifactArguments[1].position == 0 &&
      testRoundTrip.value->tests.front().artifactArguments[0].target == "app");
  assert(testRoundTrip.value->targets.front().systemRequirements.size() == 3);
  assert(testRoundTrip.value->targets.front().systemRequirements.front().visibility == UsageVisibility::private_);
  assert(testRoundTrip.value->targets.front().systemRequirements.front().kind == SystemRequirementKind::threads);
  assert(testRoundTrip.value->targets.front().systemRequirements[1].kind == SystemRequirementKind::math);
  assert(testRoundTrip.value->targets.front().systemRequirements.back().kind == SystemRequirementKind::apple_framework &&
      testRoundTrip.value->targets.front().systemRequirements.back().name == "Foundation");
  assert(testRoundTrip.value->targets.front().compileRequirements.size() == 1);
  const auto &compileRoundTrip = testRoundTrip.value->targets.front().compileRequirements.front();
  assert(compileRoundTrip.visibility == UsageVisibility::private_);
  assert(compileRoundTrip.options.exceptions == false && compileRoundTrip.options.rtti == true && compileRoundTrip.options.pic == false);
  assert(compileRoundTrip.options.msvcRuntime == vix::engine::native::NativeMsvcRuntime::static_debug);
  assert(compileRoundTrip.options.warnings == NativeWarningMode::strict && compileRoundTrip.options.warningsAsErrors == false);
  const auto &headerRoundTrip = testRoundTrip.value->targets.front().configuredHeaders.front();
  assert(headerRoundTrip.visibility == UsageVisibility::private_);
  assert(headerRoundTrip.input == "config.in" && headerRoundTrip.output == "public/config.hpp");
  assert(headerRoundTrip.values == testProject.targets.front().configuredHeaders.front().values);
  const auto &pathDefinitions = testRoundTrip.value->targets.front().pathDefinitions;
  assert(pathDefinitions.size() == 3 && pathDefinitions[0].source == "." && pathDefinitions[0].target.empty());
  assert(pathDefinitions[1].tool == "c++" && pathDefinitions[1].visibility == UsageVisibility::private_);
  assert(pathDefinitions[2].target == "app" && pathDefinitions[2].source.empty() && pathDefinitions[2].tool.empty());
  assert(testRoundTrip.value->targets.front().platformRequirements.size() == 1);
  const auto &platformRoundTrip = testRoundTrip.value->targets.front().platformRequirements.front();
  assert(platformRoundTrip.operatingSystems == platformRequirements.operatingSystems);
  assert(platformRoundTrip.architectures == platformRequirements.architectures);
  assert(platformRoundTrip.includes.front().visibility == UsageVisibility::private_);
  assert(platformRoundTrip.includes.front().paths == platformRequirements.includes.front().paths);
  assert(platformRoundTrip.definitions.front().values == platformRequirements.definitions.front().values);
  assert(platformRoundTrip.compileRequirements.front().options == compileOptions);
  assert(platformRoundTrip.systemRequirements.size() == 3);
  assert(platformRoundTrip.systemRequirements.front().kind == SystemRequirementKind::windows_sockets);
  assert(platformRoundTrip.systemRequirements.back().kind == SystemRequirementKind::windows_advapi);
  const auto &sourceRoundTrip = testRoundTrip.value->targets.front().sourceGroups.front();
  assert(sourceRoundTrip.sources == std::vector<std::string>{"platform.cpp"});
  assert(sourceRoundTrip.operatingSystems == std::vector<NativeOperatingSystem>{NativeOperatingSystem::windows});
  assert(sourceRoundTrip.architectures == std::vector<NativeArchitecture>{NativeArchitecture::aarch64});
  assert(testRoundTrip.value->enabledFeatures == testProject.enabledFeatures);
  assert(testRoundTrip.value->members.front().features == testProject.members.front().features);
  assert(testRoundTrip.value->members.front().requiresFeatures == testProject.members.front().requiresFeatures);
  assert(testRoundTrip.value->targets.front().localUses.front().requiresFeatures == std::vector<std::string>{"network"});
  assert(testRoundTrip.value->features.size() == 2);
  assert(testRoundTrip.value->features.front().conflicts == testProject.features.front().conflicts);
  assert(testRoundTrip.value->targets.front().requiresFeatures == std::vector<std::string>{"network"});
  assert(testRoundTrip.value->targets.front().featureUses.front().requiresFeatures == std::vector<std::string>{"offline"});
  const auto testSecond = serialize_native_manifest(*testRoundTrip.value);
  assert(testSecond.valid() && testSecond.text == testSerialized.text);
  auto emptyMemberChoice = testProject;
  emptyMemberChoice.members.front().features = std::vector<std::string>{};
  const auto emptyMemberText = serialize_native_manifest(emptyMemberChoice);
  assert(emptyMemberText.valid());
  const auto emptyMemberParsed = parse_native_manifest_text(*emptyMemberText.text);
  assert(emptyMemberParsed.valid() && emptyMemberParsed.value->members.front().features && emptyMemberParsed.value->members.front().features->empty());
  emptyMemberChoice.members.front().features.reset();
  const auto absentMemberText = serialize_native_manifest(emptyMemberChoice);
  assert(absentMemberText.valid());
  const auto absentMemberParsed = parse_native_manifest_text(*absentMemberText.text);
  assert(absentMemberParsed.valid() && !absentMemberParsed.value->members.front().features);
  auto negativeProject = testProject;
  negativeProject.tests.front().runner.clear();
  negativeProject.targets.front().defaultBuild = false;
  negativeProject.targets.front().sourceGroups.clear(); // This registration checks one unconditional source.
  negativeProject.tests.front().kind = NativeTestKind::compile_fail;
  negativeProject.tests.front().arguments.clear();
  negativeProject.tests.front().artifactArguments.clear();
  negativeProject.tests.front().expectedDiagnostic = "literal marker";
  negativeProject.tests.front().expectedExitCode = 0; // Omitted means any ordinary nonzero exit.
  const auto negativeSerialized = serialize_native_manifest(negativeProject);
  assert(negativeSerialized.valid());
  const auto negativeRoundTrip = parse_native_manifest_text(*negativeSerialized.text);
  assert(negativeRoundTrip.valid());
  assert(!negativeRoundTrip.value->targets.front().defaultBuild);
  assert(negativeRoundTrip.value->tests.front().kind == NativeTestKind::compile_fail);
  assert(negativeRoundTrip.value->tests.front().expectedDiagnostic == "literal marker");
  assert(negativeRoundTrip.value->tests.front().expectedExitCode == 0);
  auto positiveProject = negativeProject;
  positiveProject.tests.front().kind = NativeTestKind::compile_pass;
  positiveProject.tests.front().expectedDiagnostic.clear();
  const auto positiveSerialized = serialize_native_manifest(positiveProject);
  assert(positiveSerialized.valid());
  const auto positiveRoundTrip = parse_native_manifest_text(*positiveSerialized.text);
  assert(positiveRoundTrip.valid());
  assert(positiveRoundTrip.value->tests.front().kind == NativeTestKind::compile_pass);
  assert(positiveRoundTrip.value->tests.front().expectedDiagnostic.empty());
  auto configuredSourceProject = testProject;
  configuredSourceProject.targets.front().configuredSources = {{"implementation.in", "generated.cpp", {{"VALUE", "41"}}}};
  const auto configuredSourceText = serialize_native_manifest(configuredSourceProject);
  assert(configuredSourceText.valid());
  const auto configuredSourceRoundTrip = parse_native_manifest_text(*configuredSourceText.text);
  assert(configuredSourceRoundTrip.valid());
  const auto &configuredSource = configuredSourceRoundTrip.value->targets.front().configuredSources.front();
  assert(configuredSource.input == "implementation.in" && configuredSource.output == "generated.cpp");
  assert(configuredSource.values.front().first == "VALUE" && configuredSource.values.front().second == "41");
  auto ipoProject = testProject;
  ipoProject.targets.front().interproceduralOptimization = true;
  const auto ipoText = serialize_native_manifest(ipoProject);
  assert(ipoText.valid());
  const auto ipoRoundTrip = parse_native_manifest_text(*ipoText.text);
  assert(ipoRoundTrip.valid() && ipoRoundTrip.value->targets.front().interproceduralOptimization == true);
  ipoProject.targets.front().interproceduralOptimization = false;
  const auto noIpoText = serialize_native_manifest(ipoProject);
  assert(noIpoText.valid());
  const auto noIpoRoundTrip = parse_native_manifest_text(*noIpoText.text);
  assert(noIpoRoundTrip.valid() && noIpoRoundTrip.value->targets.front().interproceduralOptimization == false);
  ipoProject.targets.front().interproceduralOptimization.reset();
  ipoProject.targets.front().interproceduralOptimizationProfiles = {false, true};
  const auto profileIpoText = serialize_native_manifest(ipoProject);
  assert(profileIpoText.valid());
  const auto profileIpoRoundTrip = parse_native_manifest_text(*profileIpoText.text);
  assert(profileIpoRoundTrip.valid());
  const auto &profileIpo = profileIpoRoundTrip.value->targets.front();
  assert(!profileIpo.interproceduralOptimization && profileIpo.interproceduralOptimizationProfiles.debug == false &&
      profileIpo.interproceduralOptimizationProfiles.release == true);
  const auto stableProfileIpoText = serialize_native_manifest(*profileIpoRoundTrip.value);
  assert(stableProfileIpoText.valid() && *stableProfileIpoText.text == *profileIpoText.text);
  ipoProject.targets.front().interproceduralOptimizationProfiles.debug.reset();
  const auto releaseOnlyIpoText = serialize_native_manifest(ipoProject);
  assert(releaseOnlyIpoText.valid());
  const auto releaseOnlyIpoRoundTrip = parse_native_manifest_text(*releaseOnlyIpoText.text);
  assert(releaseOnlyIpoRoundTrip.valid() && !releaseOnlyIpoRoundTrip.value->targets.front().interproceduralOptimizationProfiles.debug);
  constexpr auto generatedManifest = R"toml(format=2
[project]
name="generated"
[[generators]]
name="schema"
tool={host-target="codegen"}
arguments=["{input:0}","{output:0}","literal argument with spaces"]
inputs=["schema.data"]
outputs=["include/generated.hpp"]
environment={EMPTY="", MODE="test"}
inherit-environment=["PATH"]
working-directory="private work"
timeout-ms=500
[[targets]]
name="codegen"
kind="executable"
host-tool=true
sources=["codegen.cpp"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
generators=["schema"]
generated-includes=[{generator="schema",path="include",visibility="private"}]
)toml";
  const auto generated = parse_native_manifest_text(generatedManifest);
  assert(generated.valid());
  const auto generatedText = serialize_native_manifest(*generated.value);
  assert(generatedText.valid());
  const auto generatedAgain = parse_native_manifest_text(*generatedText.text);
  assert(generatedAgain.valid() && generatedAgain.value->generators.size() == 1 && generatedAgain.value->targets.front().hostTool);
  const auto &generator = generatedAgain.value->generators.front();
  assert(generator.hostTarget == "codegen" && generator.arguments.back() == "literal argument with spaces" &&
      generator.environment.front().second.empty() && generator.timeout.count() == 500 && generator.workingDirectory == "private work");
  assert(generatedAgain.value->targets.back().generatedIncludes.front().path == "include" &&
      generatedAgain.value->targets.back().generatorUses.front() == "schema");
  const auto generatedStable = serialize_native_manifest(*generatedAgain.value);
  assert(generatedStable.valid() && generatedStable.text == generatedText.text);
  manifest_tests();
  contract_tests();
  lock_tests();
  location_tests();
  native_manifest_mutation_tests();
  auto stdoutProject = *generated.value;
  stdoutProject.generators.front().arguments = {"{input:0}"};
  stdoutProject.generators.front().stdoutOutput = stdoutProject.generators.front().outputs.front();
  const auto stdoutText = serialize_native_manifest(stdoutProject);
  assert(stdoutText.valid());
  const auto stdoutRoundTrip = parse_native_manifest_text(*stdoutText.text);
  assert(stdoutRoundTrip.valid() && stdoutRoundTrip.value->generators.front().stdoutOutput == stdoutProject.generators.front().stdoutOutput);

  const auto tripleConditions = parse_native_manifest_text(R"toml(format=2
[project]
name="compiler-target-conditions"
[[targets]]
name="provider"
kind="static"
[[targets.source-groups]]
sources=["provider.cpp"]
when={triple=["wasm32-wasip2","wasm32-wasip1"]}
[[targets.platform-requirements]]
when={os=["wasi"],triple=["wasm32-wasip2","wasm32-wasip1"]}
compile={public={exceptions=false}}
)toml");
  assert(tripleConditions.valid());
  const auto serializedTriples = serialize_native_manifest(*tripleConditions.value);
  assert(serializedTriples.valid());
  const auto restoredTriples = parse_native_manifest_text(*serializedTriples.text);
  assert(restoredTriples.valid());
  assert(restoredTriples.value->targets.front().sourceGroups.front().compilerTargets ==
      tripleConditions.value->targets.front().sourceGroups.front().compilerTargets);
  assert(restoredTriples.value->targets.front().platformRequirements.front().compilerTargets ==
      tripleConditions.value->targets.front().platformRequirements.front().compilerTargets);
  const auto stableTriples = serialize_native_manifest(*restoredTriples.value);
  assert(stableTriples.valid() && stableTriples.text == serializedTriples.text);

  auto androidConditions = *tripleConditions.value;
  auto &androidSource = androidConditions.targets.front().sourceGroups.front();
  androidSource.operatingSystems = {NativeOperatingSystem::android};
  androidSource.compilerTargets.clear(); androidSource.minimumAndroidApi = 21;
  auto &androidRequirements = androidConditions.targets.front().platformRequirements.front();
  androidRequirements.operatingSystems = {NativeOperatingSystem::android};
  androidRequirements.compilerTargets.clear(); androidRequirements.minimumAndroidApi = 21;
  const auto androidText = serialize_native_manifest(androidConditions);
  assert(androidText.valid());
  const auto androidRoundTrip = parse_native_manifest_text(*androidText.text);
  assert(androidRoundTrip.valid() && androidRoundTrip.value->targets.front().sourceGroups.front().minimumAndroidApi == 21 &&
      androidRoundTrip.value->targets.front().platformRequirements.front().minimumAndroidApi == 21);

  const auto classified = parse_native_manifest_text(R"(format=2
[project]
name="classified-includes"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
includes={private=["owned"]}
system-includes={private=["vendor"]}
compile={private={warning-options={gnu=["-Wundef"],msvc=["/we4242"]}}}
)");
  assert(classified.valid());
  const auto classifiedText = serialize_native_manifest(*classified.value);
  assert(classifiedText.valid());
  const auto classifiedAgain = parse_native_manifest_text(*classifiedText.text);
  assert(classifiedAgain.valid() && classifiedAgain.value->targets.front().includes.size() == 2);
  assert(!classifiedAgain.value->targets.front().includes.front().system && classifiedAgain.value->targets.front().includes.back().system);
  assert(classifiedAgain.value->targets.front().compileRequirements.front().options == classified.value->targets.front().compileRequirements.front().options);
  const auto classifiedStable = serialize_native_manifest(*classifiedAgain.value);
  assert(classifiedStable.valid() && classifiedStable.text == classifiedText.text);
  auto combinedClassifications = *classified.value;
  auto extraWarning = combinedClassifications.targets.front().compileRequirements.front();
  extraWarning.options.gnuWarningOptions = {"-Wshadow"};
  combinedClassifications.targets.front().compileRequirements.push_back(extraWarning);
  const auto combinedText = serialize_native_manifest(combinedClassifications);
  assert(combinedText.valid());
  const auto combinedAgain = parse_native_manifest_text(*combinedText.text);
  assert(combinedAgain.valid() && combinedAgain.value->targets.front().compileRequirements.front().options.gnuWarningOptions ==
      std::vector<std::string>({"-Wundef", "-Wshadow"}) &&
      combinedAgain.value->targets.front().compileRequirements.front().options.msvcWarningOptions == std::vector<std::string>({"/we4242"}));

  const auto platformImports = parse_native_manifest_text(R"(format=2
[project]
name="platform-imports"
[[targets]]
name="core"
kind="static"
[[targets.platform-artifacts]]
file="lib/core.lib"
when={os=["windows"],architecture=["x86_64"]}
[[targets.platform-artifacts]]
file="lib/libcore.a"
when={os=["android"],triple=["aarch64-linux-android21"],android-api-min=21}
)");
  assert(platformImports.valid());
  const auto importsText = serialize_native_manifest(*platformImports.value);
  assert(importsText.valid());
  const auto importsAgain = parse_native_manifest_text(*importsText.text);
  assert(importsAgain.valid() && importsAgain.value->targets.front().platformArtifacts.size() == 2);
  assert(importsAgain.value->targets.front().platformArtifacts.front().file == "lib/core.lib" &&
      importsAgain.value->targets.front().platformArtifacts.back().minimumAndroidApi == 21 &&
      importsAgain.value->targets.front().platformArtifacts.back().compilerTargets == std::vector<std::string>({"aarch64-linux-android21"}));
  const auto importsStable = serialize_native_manifest(*importsAgain.value);
  assert(importsStable.valid() && importsStable.text == importsText.text);

  auto systemProject = *platformImports.value;
  systemProject.targets.front().systemRequirements = {{UsageVisibility::public_, SystemRequirementKind::dynamic_loader},
      {UsageVisibility::public_, SystemRequirementKind::windows_user}, {UsageVisibility::public_, SystemRequirementKind::windows_gdi}};
  const auto systemText = serialize_native_manifest(systemProject);
  assert(systemText.valid());
  const auto systemAgain = parse_native_manifest_text(*systemText.text);
  assert(systemAgain.valid());
  const auto &newSystem = systemAgain.value->targets.front().systemRequirements;
  const auto &oldSystem = systemProject.targets.front().systemRequirements;
  assert(newSystem.size() == oldSystem.size());
  for (std::size_t index = 0; index < oldSystem.size(); ++index)
    assert(newSystem[index].kind == oldSystem[index].kind && newSystem[index].visibility == oldSystem[index].visibility &&
        newSystem[index].name == oldSystem[index].name);

  auto excludedProject = systemProject;
  excludedProject.features = {{"backend"}};
  NativeTarget fallback;
  fallback.name = "fallback"; fallback.kind = TargetKind::interface_library;
  excludedProject.targets.front().featureUses = {{UsageVisibility::public_, "fallback", {}, {"backend"}}};
  excludedProject.targets.push_back(fallback);
  const auto excludedText = serialize_native_manifest(excludedProject);
  assert(excludedText.valid());
  const auto excludedAgain = parse_native_manifest_text(*excludedText.text);
  assert(excludedAgain.valid() && excludedAgain.value->targets.front().featureUses.front().requiresFeatures.empty() &&
      excludedAgain.value->targets.front().featureUses.front().excludesFeatures == std::vector<std::string>{"backend"});
  const auto excludedStable = serialize_native_manifest(*excludedAgain.value);
  assert(excludedStable.valid() && excludedStable.text == excludedText.text);
  auto availabilityProject = excludedProject;
  availabilityProject.targets.front().artifactUses = {{"producer", {NativeOperatingSystem::linux_}, {NativeArchitecture::x86_64}}};
  NativeTarget producer; producer.name = "producer"; producer.kind = TargetKind::executable; producer.sources = {"producer.cpp"};
  availabilityProject.targets.push_back(producer);
  const auto availabilityText = serialize_native_manifest(availabilityProject);
  assert(availabilityText.valid());
  const auto availabilityAgain = parse_native_manifest_text(*availabilityText.text);
  assert(availabilityAgain.valid());
  const auto &availability = availabilityAgain.value->targets.front().artifactUses;
  assert(availability.size() == 1 && availability.front().target == "producer" &&
      availability.front().operatingSystems == std::vector<NativeOperatingSystem>{NativeOperatingSystem::linux_} &&
      availability.front().architectures == std::vector<NativeArchitecture>{NativeArchitecture::x86_64});
  const auto availabilityStable = serialize_native_manifest(*availabilityAgain.value);
  assert(availabilityStable.valid() && availabilityStable.text == availabilityText.text);
  auto policyProject = availabilityProject;
  TestRegistration policyTest{"policy", "producer"}; policyTest.skipExitCode = 77; policyTest.runSerial = true;
  policyTest.operatingSystems = {NativeOperatingSystem::linux_}; policyTest.architectures = {NativeArchitecture::x86_64};
  policyProject.tests.push_back(policyTest);
  const auto policyText = serialize_native_manifest(policyProject);
  assert(policyText.valid());
  const auto policyAgain = parse_native_manifest_text(*policyText.text);
  assert(policyAgain.valid() && policyAgain.value->tests.back().skipExitCode == 77 && policyAgain.value->tests.back().runSerial &&
      policyAgain.value->tests.back().operatingSystems == policyTest.operatingSystems &&
      policyAgain.value->tests.back().architectures == policyTest.architectures);
  const auto policyStable = serialize_native_manifest(*policyAgain.value);
  assert(policyStable.valid() && policyStable.text == policyText.text);

  const auto published = parse_native_manifest_text(R"(format=2
[project]
name="public-sdk-roundtrip"
[[targets]]
name="API"
kind="static"
sources=["api.cpp"]
uses=[{target="A",visibility="public"},{target="B",visibility="private"},{target="A",visibility="public"}]
public-headers=[{root="public include",files=["vix/api.hpp","vix/detail/value.hpp"]}]
[[targets]]
name="A"
kind="interface"
[[targets]]
name="B"
kind="interface"
)");
  if (!published.valid()) throw std::runtime_error("public SDK manifest fixture failed to parse");
  const auto publishedText = serialize_native_manifest(*published.value);
  if (!publishedText.valid()) throw std::runtime_error("public SDK manifest fixture failed to serialize");
  const auto publishedAgain = parse_native_manifest_text(*publishedText.text);
  if (!publishedAgain.valid()) throw std::runtime_error("serialized public SDK manifest failed to parse");
  const auto &publishedTarget = publishedAgain.value->targets.front();
  if (publishedTarget.uses.size() != 3 || publishedTarget.uses[0].target != "A" ||
      publishedTarget.uses[0].visibility != UsageVisibility::public_ || publishedTarget.uses[1].target != "B" ||
      publishedTarget.uses[1].visibility != UsageVisibility::private_ || publishedTarget.uses[2].target != "A" ||
      publishedTarget.uses[2].visibility != UsageVisibility::public_)
    throw std::runtime_error("native manifest serialization changed significant link order or visibility");
  if (publishedTarget.publicHeaders.size() != 1 || publishedTarget.publicHeaders.front().root != "public include" ||
      publishedTarget.publicHeaders.front().files != std::vector<std::string>{"vix/api.hpp", "vix/detail/value.hpp"})
    throw std::runtime_error("native manifest serialization discarded the public header inventory");
  const auto publishedStable = serialize_native_manifest(*publishedAgain.value);
  if (!publishedStable.valid() || publishedStable.text != publishedText.text)
    throw std::runtime_error("public SDK manifest serialization is not stable");

}
