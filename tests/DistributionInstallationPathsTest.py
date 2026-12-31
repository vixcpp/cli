#!/usr/bin/env python3
"""Exercise native installation locators in isolated child environments."""

import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def main() -> None:
    require(sys.version_info >= (3, 11), "installation path tests require Python 3.11 or newer")
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, required=True)
    runtime = parser.parse_args().runtime.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="vix-installation-paths-") as temporary:
        root = Path(temporary)
        user = root / "home \u00e9 with spaces"
        base = {key: value for key, value in os.environ.items()
                if key.upper() not in {"VIX_HOME", "HOME", "XDG_DATA_HOME", "LOCALAPPDATA"}}
        base["HOME"] = str(user)
        base["LOCALAPPDATA"] = str(root / "local data \u00e9")

        def check(extra: dict[str, str], expected: tuple[Path, Path] | None = None,
                  error: str = "") -> None:
            result = subprocess.run([str(runtime), "--installation-paths"],
                                    env={**base, **extra}, text=True, encoding="utf-8",
                                    capture_output=True, timeout=15, check=False)
            if expected is None:
                require(result.returncode == 2 and error in result.stderr and not result.stdout,
                        f"invalid environment was not rejected precisely: {result.returncode} {result.stderr}")
            else:
                require(result.returncode == 0 and result.stdout.splitlines() == [p.as_posix() for p in expected],
                        f"native installation locator mismatch: {result.returncode} {result.stdout!r} {result.stderr}")

        explicit = root / "explicit \u00e9 home"
        exposed = explicit / "bin/vix.exe" if os.name == "nt" else user / ".local/bin/vix"
        check({"VIX_HOME": str(explicit)}, (explicit, exposed))
        check({"VIX_HOME": "relative/path"}, error="VIX_HOME")
        if os.name == "nt":
            local = root / "local data \u00e9" / "Programs/Vix"
            check({}, (local, local / "bin/vix.exe"))
            check({"VIX_HOME": ""}, (local, local / "bin/vix.exe"))
            check({"LOCALAPPDATA": "relative/path"}, error="LOCALAPPDATA")
            check({"LOCALAPPDATA": ""}, error="LOCALAPPDATA")
        else:
            ordinary = user / ".local/share/vix"
            check({}, (ordinary, exposed))
            check({"VIX_HOME": ""}, (ordinary, exposed))
            xdg = root / "XDG \u00e9 data"
            check({"XDG_DATA_HOME": str(xdg)}, (xdg / "vix", exposed))
            check({"XDG_DATA_HOME": "relative/path"}, error="XDG_DATA_HOME")
            check({"HOME": "relative/path"}, error="HOME")
            check({"HOME": ""}, error="HOME")
        require(not user.exists() and not explicit.exists(), "locator inspection unexpectedly created installation state")


if __name__ == "__main__":
    main()
