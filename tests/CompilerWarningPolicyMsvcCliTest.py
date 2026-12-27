#!/usr/bin/env python3
"""Verify the practical warning policy in a Vix-owned MSVC target."""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="vix-msvc-warning-policy-") as temp:
        project = Path(temp)
        source = project / "main.cpp"
        source.write_text(
            "int practical(int parameter) { int unused = 1; return parameter; }\n"
            "int optional(int parameter) { return 0; }\n"
            "int main() { return practical(1) + optional(1) - 1; }\n"
        )
        (project / "vix.toml").write_text(
            'format = 1\n[project]\nname = "msvc-warning-policy"\n'
            '[[targets]]\nname = "app"\nkind = "executable"\nsources = ["main.cpp"]\n'
        )
        env = os.environ.copy()
        env["NO_COLOR"] = "1"

        def build():
            result = subprocess.run(
                [str(args.cli), "build"], cwd=project, env=env,
                text=True, capture_output=True, timeout=120,
            )
            assert result.returncode == 0, (result.stdout, result.stderr)
            return result.stdout + result.stderr

        default = build()
        assert "C4189" in default, default
        assert "C4100" not in default, default

        source.write_text(
            '#pragma warning(default: 4100)\n' + source.read_text()
        )
        explicit = build()
        assert "C4100" in explicit, explicit

    print("MSVC practical warning, optional parameter warning, and source override passed")


if __name__ == "__main__":
    main()
