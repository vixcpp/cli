"""Run an existing compatibility fixture in an owned disposable directory.

This is qualification orchestration, not Vix's internal construction path or
a filesystem sandbox. The selected repository script remains executable code.
"""

import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("executable", type=Path)
    parser.add_argument("--script", type=Path, required=True)
    parser.add_argument("--executable-variable", required=True)
    parser.add_argument("--input", action="append", default=[], metavar="NAME=PATH")
    parser.add_argument("--cmake", default="cmake")
    arguments = parser.parse_args()
    executable = arguments.executable.resolve(strict=True)
    script = arguments.script.resolve(strict=True)
    if not executable.is_file() or not script.is_file():
        parser.error("the fixture executable and script must be regular files")
    values = {arguments.executable_variable: executable}
    for declaration in arguments.input:
        name, separator, path = declaration.partition("=")
        if not separator or not path or name in values:
            parser.error("fixture inputs require unique NAME=PATH values")
        values[name] = Path(path).resolve(strict=True)
    if any(not re.fullmatch(r"[A-Z_][A-Z0-9_]*", name) for name in values):
        parser.error("fixture variables require uppercase identifier names")
    command = [arguments.cmake, *[f"-D{name}={path}" for name, path in values.items()], "-P", str(script)]
    with tempfile.TemporaryDirectory(prefix="vix-cmake-fixture-") as temporary:
        root = Path(temporary)
        for name in ("home", "cache", "config", "data", "state"):
            (root / name).mkdir()
        environment = dict(os.environ, HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                           XDG_CONFIG_HOME=str(root / "config"), XDG_DATA_HOME=str(root / "data"),
                           XDG_STATE_HOME=str(root / "state"), CMAKE_BUILD_PARALLEL_LEVEL="1")
        result = subprocess.run(command, cwd=root, env=environment)
        return result.returncode if result.returncode >= 0 else 128 - result.returncode


if __name__ == "__main__":
    sys.exit(main())
