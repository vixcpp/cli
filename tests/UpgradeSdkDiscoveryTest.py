"""Verify CLI builds discover the SDK shipped beside their running executable."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


source = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="vix-upgrade-sdk-discovery-") as temp:
    root = Path(temp)
    executable_name = "vix.exe" if os.name == "nt" else "vix"

    def install_fixture(version, marker):
        installation = root / "installation with spaces" / "versions" / version
        executable = installation / "bin" / executable_name
        executable.parent.mkdir(parents=True)
        shutil.copy2(source, executable)
        executable.chmod(executable.stat().st_mode | 0o111)

        (installation / "include" / "vix").mkdir(parents=True)
        (installation / "share" / "vix").mkdir(parents=True)
        (installation / "include" / "vix" / "Print.hpp").write_text(
            "#pragma once\n"
            "#include <iostream>\n"
            "namespace vix { inline bool print(const char *text) { "
            f"std::cout << \"{marker}: \" << text << '\\n'; return true; }}}}\n"
        )
        package = installation / "lib" / "cmake" / "Vix"
        package.mkdir(parents=True)
        (package / "VixConfig.cmake").write_text(
            "set(Vix_Standard_FOUND TRUE)\n"
            "get_filename_component(_vix_prefix \"${CMAKE_CURRENT_LIST_DIR}/../../..\" ABSOLUTE)\n"
            "add_library(vix::vix_standard INTERFACE IMPORTED)\n"
            "set_target_properties(vix::vix_standard PROPERTIES "
            "INTERFACE_INCLUDE_DIRECTORIES \"${_vix_prefix}/include\")\n"
        )
        return executable, package

    first_executable, first_package = install_fixture("2.4.0", "selected-sdk-one")
    second_executable, second_package = install_fixture("2.5.0", "selected-sdk-two")

    decoy = root / "decoy" / "lib" / "cmake" / "Vix"
    decoy.mkdir(parents=True)
    decoy_prefix = root / "decoy"
    (decoy_prefix / "include" / "vix").mkdir(parents=True)
    (decoy_prefix / "include" / "vix" / "Print.hpp").write_text(
        "#pragma once\n"
        "#include <iostream>\n"
        "namespace vix { inline bool print(const char *text) { "
        "std::cout << \"explicit-sdk: \" << text << '\\n'; return true; } }\n"
    )
    (decoy / "VixConfig.cmake").write_text(
        "set(Vix_Standard_FOUND TRUE)\n"
        "get_filename_component(_vix_prefix \"${CMAKE_CURRENT_LIST_DIR}/../../..\" ABSOLUTE)\n"
        "add_library(vix::vix_standard INTERFACE IMPORTED)\n"
        "set_target_properties(vix::vix_standard PROPERTIES "
        "INTERFACE_INCLUDE_DIRECTORIES \"${_vix_prefix}/include\")\n"
    )

    env = dict(os.environ)
    env.update({
        "HOME": str(root / "home"),
        "XDG_DATA_HOME": str(root / "data"),
        "XDG_CACHE_HOME": str(root / "cache"),
        "XDG_CONFIG_HOME": str(root / "config"),
        "CMAKE_PREFIX_PATH": str(root / "decoy"),
        "NO_COLOR": "1",
    })
    env.pop("VIX_ROOT", None)
    for name in ("HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_CONFIG_HOME"):
        Path(env[name]).mkdir(parents=True, exist_ok=True)

    project = root / "workspace with spaces" / "sdk-project"

    def run(executable, arguments, cwd=root):
        result = subprocess.run(
            [str(executable), *arguments],
            cwd=cwd,
            env=env,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=120,
        )
        assert result.returncode == 0, (
            arguments, result.returncode, result.stdout.decode(errors="replace"),
            result.stderr.decode(errors="replace")
        )
        return result

    run(first_executable, ["new", str(project)])
    run(first_executable, ["build"], cwd=project)
    cache = project / ".vix" / "build"
    cache_files = list(cache.rglob("CMakeCache.txt"))
    assert len(cache_files) == 1, cache_files
    cache_text = cache_files[0].read_text(errors="replace")
    assert str(first_package) in cache_text, "first selected SDK was not recorded by CMake"
    assert str(first_package.parent.parent.parent) in cache_text, "Vix did not record selected SDK ownership"
    first_result = run(first_executable, ["run", "--diagnostics=off"], cwd=project)
    assert b"selected-sdk-one: Hello, world!" in first_result.stdout, first_result.stdout

    run(second_executable, ["build"], cwd=project)
    cache_text = cache_files[0].read_text(errors="replace")
    assert str(second_package) in cache_text, (
        "CMake retained the previous selected SDK: " + "\n".join(
            line for line in cache_text.splitlines() if "Vix_DIR" in line or "VIX_SELECTED_SDK" in line
        )
    )
    second_result = run(second_executable, ["run", "--diagnostics=off"], cwd=project)
    assert b"selected-sdk-two: Hello, world!" in second_result.stdout, second_result.stdout

    cache_text = cache_files[0].read_text(errors="replace")
    selected_assignment = f"Vix_DIR:PATH={second_package}"
    assert selected_assignment in cache_text, "expected the Vix-owned SDK cache entry"
    cache_files[0].write_text(
        cache_text.replace(selected_assignment, f"Vix_DIR:PATH={decoy}")
    )
    run(second_executable, ["build"], cwd=project)
    third_result = run(second_executable, ["run", "--diagnostics=off"], cwd=project)
    assert b"explicit-sdk: Hello, world!" in third_result.stdout, third_result.stdout

print("Managed installation SDK discovery regression PASS")
