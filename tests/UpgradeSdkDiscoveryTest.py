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
    installation = root / "installation with spaces" / "versions" / "2.4.0"
    executable = installation / "bin" / ("vix.exe" if os.name == "nt" else "vix")
    executable.parent.mkdir(parents=True)
    shutil.copy2(source, executable)
    executable.chmod(executable.stat().st_mode | 0o111)

    (installation / "include" / "vix").mkdir(parents=True)
    (installation / "share" / "vix").mkdir(parents=True)
    (installation / "include" / "vix" / "Print.hpp").write_text(
        "#pragma once\n"
        "#include <iostream>\n"
        "namespace vix { inline bool print(const char *text) { "
        "std::cout << \"selected-sdk: \" << text << '\\n'; return true; } }\n"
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

    decoy = root / "decoy" / "lib" / "cmake" / "Vix"
    decoy.mkdir(parents=True)
    (decoy / "VixConfig.cmake").write_text(
        'message(FATAL_ERROR "the selected installation SDK was not preferred; prefixes=$ENV{CMAKE_PREFIX_PATH}")\n'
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

    def run(arguments, cwd=root):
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

    run(["new", str(project)])
    run(["build"], cwd=project)
    result = run(["run", "--diagnostics=off"], cwd=project)
    assert b"selected-sdk: Hello, world!" in result.stdout, result.stdout

print("Managed installation SDK discovery regression PASS")
