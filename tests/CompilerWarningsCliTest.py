#!/usr/bin/env python3
"""Real GCC/Clang warning presentation through standalone and native builds."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    args = parser.parse_args()
    compilers = [(name, shutil.which(name)) for name in ("g++", "clang++")]
    compilers = [(name, path) for name, path in compilers if path]
    if not compilers:
        print("NOT RUN: compiler warning presentation requires GCC or Clang")
        return 77
    with tempfile.TemporaryDirectory(prefix="vix-warnings-") as temp:
        root = Path(temp)
        for compiler_name, compiler in compilers:
            project = root / compiler_name
            project.mkdir()
            source = project / "main.cpp"
            source.write_text(
                '#warning "unknown fixture warning"\n'
                'int main() {\n'
                '  int unused = 1;\n'
                '  return 0;\n'
                '}\n'
            )
            env = dict(os.environ, CXX=compiler, NO_COLOR="1")

            def run(*command):
                return subprocess.run([str(args.cli), *command], cwd=project,
                                      env=env, text=True, capture_output=True,
                                      timeout=40)

            built = run("build", "main.cpp", "-o", "app")
            assert built.returncode == 0, (compiler_name, built.stdout, built.stderr)
            assert (project / "app").is_file()
            assert "warning[C0000]" in built.stderr and "warning[C5001]" in built.stderr, built.stderr
            assert "main.cpp:1:" in built.stderr and "main.cpp:3:" in built.stderr
            assert "\x1b" not in built.stdout + built.stderr

            promoted = run("build", "main.cpp", "-c=-Werror", "-o", "app-error")
            assert promoted.returncode != 0, (compiler_name, promoted.stdout, promoted.stderr)
            assert "error[C0000]" in promoted.stderr and "main.cpp:" in promoted.stderr

            (project / "vix.toml").write_text(
                'format=1\n[project]\nname="warnings"\n'
                '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
            )
            native = run("build")
            assert native.returncode == 0, (compiler_name, native.stdout, native.stderr)
            assert "warning[C0000]" in native.stderr
            assert "main.cpp:1:" in native.stderr
            assert "\x1b" not in native.stdout + native.stderr

            template = project / "template-check.cpp"
            template.write_text(
                "template <typename T> T calculate(T value) {\n"
                "  T unused = value;\n"
                "  return value * 2;\n"
                "}\n"
                "int main() { calculate(21); calculate(2.5); return 0; }\n"
            )
            template_run = run("run", "template-check.cpp")
            assert template_run.returncode == 0, (compiler_name, template_run.stderr)
            assert template_run.stderr.count("warning[C5001]") == 2, template_run.stderr
            assert "int" in template_run.stderr and "double" in template_run.stderr
    print(f"Compiler warning presentation: {len(compilers)} compiler(s) passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
