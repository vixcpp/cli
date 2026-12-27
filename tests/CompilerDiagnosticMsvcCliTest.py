#!/usr/bin/env python3
"""Check evidence-based MSVC diagnostics in Vix-owned native builds."""

import argparse
import os
from pathlib import Path
import subprocess
import tempfile


CASES = (
    ("undeclared", "int main() { return missing_value; }\n", "C1002", "C2065"),
    ("missing-header", "#include <missing_vix_770_header.hpp>\nint main() {}\n",
     "C1001", "C1083"),
    ("static-assert", "static_assert(sizeof(int) == 0, \"expected failure\");\n"
     "int main() {}\n", "C2004", "C2338"),
    ("deleted-copy", "struct Item { Item() = default; Item(const Item&) = delete; };\n"
     "int main() { Item a; Item b(a); }\n", "C3004", "C2280"),
    ("valid", "int main() { return 0; }\n", None, None),
)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    args = parser.parse_args()
    env = os.environ.copy()
    env["NO_COLOR"] = "1"
    with tempfile.TemporaryDirectory(prefix="vix-msvc-diagnostics-") as temp:
        for name, source, catalog_code, backend_code in CASES:
            project = Path(temp) / name
            project.mkdir()
            (project / "main.cpp").write_text(source)
            (project / "vix.toml").write_text(
                'format = 1\n[project]\nname = "msvc-diagnostics"\n'
                '[[targets]]\nname = "app"\nkind = "executable"\n'
                'sources = ["main.cpp"]\n'
            )
            result = subprocess.run([str(args.cli), "build"], cwd=project,
                                    env=env, text=True, capture_output=True,
                                    timeout=120)
            output = result.stdout + result.stderr
            if catalog_code is None:
                assert result.returncode == 0, (name, output)
            else:
                assert result.returncode != 0, (name, output)
                assert f"error[{catalog_code}]" in output, (name, output)
                assert backend_code in output, (name, output)
                assert "main.cpp:" in output, (name, output)
        duplicate = Path(temp) / "duplicate-symbol"
        duplicate.mkdir()
        (duplicate / "main.cpp").write_text(
            "int duplicate_symbol_fixture() { return 0; }\n"
            "int main() { return duplicate_symbol_fixture(); }\n")
        (duplicate / "other.cpp").write_text(
            "int duplicate_symbol_fixture() { return 1; }\n")
        (duplicate / "vix.toml").write_text(
            'format = 1\n[project]\nname = "msvc-duplicate-symbol"\n'
            '[[targets]]\nname = "app"\nkind = "executable"\n'
            'sources = ["main.cpp", "other.cpp"]\n')
        result = subprocess.run([str(args.cli), "build"], cwd=duplicate,
                                env=env, text=True, capture_output=True,
                                timeout=120)
        output = result.stdout + result.stderr
        assert result.returncode != 0 and "error[L2001]" in output, output
        assert "LNK2005" in output and "duplicate_symbol_fixture" in output, output
    print("MSVC: 4/4 compiler failures, 1/1 linker failure, 1/1 valid control")


if __name__ == "__main__":
    main()
