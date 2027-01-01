"""Argument diagnostics retain status, stderr ownership and escaped evidence."""

import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("vix", type=Path)
    options = parser.parse_args()
    executable = options.vix.resolve(strict=True)
    environment = dict(os.environ, NO_COLOR="1", VIX_LOG_LEVEL="info")
    with tempfile.TemporaryDirectory(prefix="vix argument diagnostics ") as temporary:
        def invoke(arguments, values=environment):
            return subprocess.run([str(executable), *arguments], cwd=temporary, env=values,
                                  stdin=subprocess.DEVNULL, capture_output=True,
                                  text=True, encoding="utf-8", timeout=30)

        cases = [
            (2, "cannot be used together", ["--verbose", "--quiet"]),
            (2, "cannot be used together", ["--verbose", "build", "--quiet"]),
            (1, 'A similar command exists: "build"', ["buid"]),
            (1, 'A similar command exists: "build"', ["buid", "--help"]),
            (1, "unknown help topic", ["help", "completely-unknown-command"]),
            (1, "\\x1b[31m", ["unknown\x1b[31m"]),
            (2, "= help: Use: vix run --help", ["run", "--unknown-fixture-option"]),
            (2, "= help: Use: vix build --help", ["build", "--unknown-fixture-option"]),
            (2, "= help: Use: vix test --help", ["test", "--unknown-fixture-option"]),
            (2, "Usage: vix new", ["new"]),
            (2, "usage: vix add", ["add"]),
        ]
        for expected, message, arguments in cases:
            observed = invoke(arguments)
            require(observed.returncode == expected, "Unexpected argument exit: " + repr(arguments) + ": " + observed.stderr)
            require(observed.stdout == "", "Argument diagnostic leaked to stdout: " + observed.stdout)
            require(message in observed.stderr and "\x1b" not in observed.stderr and
                    observed.stderr.count("error[A0000]") == 1,
                    "Missing, duplicated or unsafe semantic diagnostic: " + observed.stderr)
        missing = invoke(["unavailable.cpp"])
        require(missing.returncode == 1 and missing.stdout == "" and
                re.search(r"error\[R0000\]: C\+\+ file not found:", missing.stderr),
                "Missing direct source diagnostic changed: " + missing.stderr)
        # Invalid logging configuration is reported without failing valid help.
        invalid = invoke(["--help"], dict(environment, VIX_LOG_LEVEL="bad\x1b[31m"))
        require(invalid.returncode == 0 and "Usage:" in invalid.stdout and
                "value: bad\\x1b[31m" in invalid.stderr and
                "error[A0000]: Invalid log level" in invalid.stderr and "\x1b" not in invalid.stderr,
                "Invalid environment diagnostic contract: " + invalid.stderr)
    print("Argument diagnostic contracts PASS: " + str(len(cases) + 2) + " scenarios")


if __name__ == "__main__":
    main()
