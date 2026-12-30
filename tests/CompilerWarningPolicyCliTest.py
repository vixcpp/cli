#!/usr/bin/env python3
"""Exercise the practical warning policy against real GCC and Clang diagnostics."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import shlex
import subprocess
import tempfile


CASES = {
    "01-assignment-if": "void check(int x, int y) { if (x = y) {} }",
    "02-assignment-while": "void check(int x, int y) { while (x = y) break; }",
    "03-assignment-for": "void check(int x, int y) { for (; x = y; ) break; }",
    "04-chained-comparison": "bool check(int a, int b, int c) { return a < b < c; }",
    "05-operator-precedence": "bool check(int a, int b, int c) { return a & b == c; }",
    "06-unused-local": "void check() { int unused = 1; }",
    "07-unused-parameter": "void check(int unused) {}",
    "08-unused-static-function": "static void unused() {}",
    "09-set-but-unused": "void check() { int value = 0; value = 1; }",
    "10-float-to-int": "int check(double value) { return value; }",
    "11-integer-narrowing": "int check(long long value) { return value; }",
    "12-signed-to-unsigned": "unsigned check(int value) { return value; }",
    "13-signed-unsigned-compare": "bool check(int left, unsigned right) { return left < right; }",
    "14-constant-overflow": "unsigned char check() { unsigned char value = 1000; return value; }",
    "15-uninitialized": "int check() { int value; return value; }",
    "16-local-address": "int* check() { int value = 1; return &value; }",
    "17-local-reference": "int& check() { int value = 1; return value; }",
    "18-init-order": "struct Item { int first; int second; Item() : second(1), first(2) {} };",
    "19-missing-return": "int check() {}",
    "20-incomplete-switch": "enum Choice { One, Two }; int check(Choice value) { switch (value) { case One: return 1; } return 0; }",
    "21-implicit-fallthrough": "int check(int value) { switch (value) { case 0: value++; case 1: return value; default: return 0; } }",
    "22-empty-if": "void check(bool value) { if (value); }",
    "23-misleading-indent": "void check(bool value, int& number) {\n  if (value)\n    number++;\n    number++;\n}",
    "24-shadow": "int check(int value) { int answer = value; { int value = answer; return value; } }",
    "25-nonvirtual-dtor": "struct Base { virtual void run() {} ~Base() {} };",
    "26-hidden-virtual": "struct Base { virtual void run(int) {} }; struct Derived : Base { void run(double) {} };",
    "27-printf-type": "void check() { std::printf(\"%d\", \"wrong\"); }",
    "28-printf-missing": "void check() { std::printf(\"%d %d\", 1); }",
    "29-printf-extra": "void check() { std::printf(\"%d\", 1, 2); }",
    "30-deprecated": "[[deprecated]] void old() {} void check() { old(); }",
    "31-nodiscard": "[[nodiscard]] int value() { return 1; } void check() { value(); }",
    "32-divide-zero": "int check(int value) { return value / 0; }",
    "33-shift-count": "int check(int value) { return value << 64; }",
    "34-intentional-assignment": "bool check(int& left, int right) { return (left = right); }",
    "35-intentionally-unused": "void check([[maybe_unused]] int parameter) { [[maybe_unused]] int value = 1; }",
    "36-explicit-fallthrough": "int check(int value) { switch (value) { case 0: value++; [[fallthrough]]; case 1: return value; default: return 0; } }",
}


DEFAULT_FLAGS = ("-Wall", "-Wextra", "-Wno-unused-parameter",
                 "-Woverloaded-virtual", "-Wformat-security", "-Wimplicit-fallthrough")
STRICT_FLAGS = ("-Wconversion", "-Wsign-conversion", "-Wshadow",
                "-Wnon-virtual-dtor", "-Wunused-parameter")
STRICT_ONLY = {7, 10, 11, 12, 24, 25}
VALID_CONTROLS = {34, 35, 36}


def invoke(command, directory, env):
    return subprocess.run(command, cwd=directory, env=env, capture_output=True,
                          text=True, timeout=45)


def has_warning(result):
    return bool(re.search(r"warning(?:\[|:)", result.stderr))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--compiler", default=os.environ.get("VIX_CLI_TEST_COMPILER", "g++"))
    args = parser.parse_args()
    compiler = shutil.which(args.compiler)
    if not compiler:
        print(f"{args.compiler} is unavailable; warning matrix is not qualified")
        return 77
    version_text = invoke([compiler, "--version"], Path.cwd(), os.environ).stdout
    is_clang = "clang" in version_text.lower()
    if is_clang:
        match = re.search(r"clang version ([0-9.]+)", version_text)
        version = match.group(1) if match else "unknown"
    else:
        version = invoke([compiler, "-dumpfullversion"], Path.cwd(), os.environ).stdout.strip()

    env = os.environ.copy()
    env.update(CXX=compiler, NO_COLOR="1", CCACHE_DISABLE="1")
    observed = {}
    with tempfile.TemporaryDirectory(prefix="vix-warning-policy-") as temp:
        root = Path(temp)
        for name, body in CASES.items():
            directory = root / name
            directory.mkdir()
            (directory / "main.cpp").write_text(
                "#include <cstdio>\n" + body + "\nint main() { return 0; }\n")
            raw = invoke([compiler, "-std=c++20", "-O0", *DEFAULT_FLAGS,
                          "-c", "main.cpp", "-o", str(directory / "raw.o")],
                         directory, env)
            built = invoke([str(args.cli), "build", "main.cpp", "-o", "app"], directory, env)
            assert raw.returncode == built.returncode == 0, (name, raw.stderr, built.stderr)
            assert (directory / "app").is_file(), name
            assert has_warning(raw) == has_warning(built), (name, raw.stderr, built.stderr)
            if has_warning(built):
                assert re.search(r"main\.cpp:\d+", built.stderr), (name, built.stderr)
                assert "[-W" in built.stderr, (name, built.stderr)
            observed[name] = has_warning(built)

            number = int(name[:2])
            if number in STRICT_ONLY:
                strict = invoke([str(args.cli), "build", "main.cpp", "-o", "strict-app",
                                 *("-c=" + flag for flag in STRICT_FLAGS)], directory, env)
                assert strict.returncode == 0 and has_warning(strict), (name, strict.stderr)
            if number in VALID_CONTROLS:
                assert not has_warning(built), (name, built.stderr)

        if (not is_clang and version.startswith("13.3")) or (is_clang and version.startswith("17.0.6")):
            expected = {name for name in CASES if int(name[:2]) not in STRICT_ONLY | VALID_CONTROLS}
            if is_clang:
                expected.discard("04-chained-comparison")
            assert {name for name, warned in observed.items() if warned} == expected, observed
            assert not any(observed[name] for name in CASES if int(name[:2]) in STRICT_ONLY), observed

        for name, suppression in (("01-assignment-if", "-Wno-parentheses"),
                                  ("06-unused-local", "-Wno-unused-variable")):
            directory = root / name
            suppressed = invoke([str(args.cli), "build", "main.cpp", "-o", "app",
                                 "-c=" + suppression], directory, env)
            assert suppressed.returncode == 0 and not has_warning(suppressed), (name, suppressed.stderr)
            assert "Compiling" in suppressed.stdout + suppressed.stderr, (name, suppressed.stdout, suppressed.stderr)
            restored = invoke([str(args.cli), "build", "main.cpp", "-o", "app"], directory, env)
            assert restored.returncode == 0 and "Up to date" in restored.stdout + restored.stderr, (
                name, restored.stdout, restored.stderr)

        case = root / "01-assignment-if"
        promoted = invoke([str(args.cli), "build", "main.cpp", "-o", "error-app",
                           "-c=-Werror"], case, env)
        assert promoted.returncode != 0 and "error[" in promoted.stderr, promoted.stderr

        broken = root / "broken"
        broken.mkdir()
        (broken / "main.cpp").write_text("int main( { return 0; }\n")
        failed = invoke([str(args.cli), "build", "main.cpp", "-o", "app"], broken, env)
        assert failed.returncode != 0 and "error[" in failed.stderr, failed.stderr

        for name, body, flag in (
            ("unsafe-delete", "struct Base { virtual void run() {} ~Base() {} }; "
             "struct Derived : Base {}; void check() { Base* value = new Derived; delete value; }",
             "-Wdelete-non-virtual-dtor"),
            ("format-security", "void check(const char* format) { std::printf(format); }",
             "-Wformat-security"),
        ):
            directory = root / name
            directory.mkdir()
            (directory / "main.cpp").write_text(
                "#include <cstdio>\n" + body + "\nint main() { return 0; }\n")
            built = invoke([str(args.cli), "build", "main.cpp", "-o", "app"], directory, env)
            expected_flag = "-Wdelete-" if is_clang and name == "unsafe-delete" else flag
            assert built.returncode == 0 and expected_flag in built.stderr, (name, built.stderr)

        for name, source in (
            ("intentional-cast", "int check(double value) { return static_cast<int>(value); }\n"),
            ("source-pragma", "#pragma GCC diagnostic ignored \"-Wunused-variable\"\n"
             "void check() { int intentionally_unused = 1; }\n"),
        ):
            directory = root / name
            directory.mkdir()
            (directory / "main.cpp").write_text(source + "int main() { return 0; }\n")
            built = invoke([str(args.cli), "build", "main.cpp", "-o", "app"], directory, env)
            assert built.returncode == 0 and not has_warning(built), (name, built.stderr)

        native = root / "native"
        native.mkdir()
        (native / "main.cpp").write_text(
            "int check(int left, int right) { if (left = right) return left; return 0; }\n"
            "int main() { return 0; }\n")
        (native / "vix.toml").write_text(
            'format = 1\n[project]\nname = "warning-policy"\n'
            '[[targets]]\nname = "app"\nkind = "executable"\nsources = ["main.cpp"]\n')
        native_build = invoke([str(args.cli), "build"], native, env)
        assert native_build.returncode == 0 and "-Wparentheses" in native_build.stderr, (
            native_build.returncode, native_build.stdout, native_build.stderr)

        external = root / "external"
        external.mkdir()
        (external / "main.cpp").write_text((native / "main.cpp").read_text())
        (external / "CMakeLists.txt").write_text(
            'cmake_minimum_required(VERSION 3.20)\nproject(warning_control LANGUAGES CXX)\n'
            'set(CMAKE_EXPORT_COMPILE_COMMANDS ON)\n'
            'add_executable(app main.cpp)\n')
        external_build = invoke([str(args.cli), "build"], external, env)
        assert external_build.returncode == 0, external_build.stderr
        databases = list(external.rglob("compile_commands.json"))
        assert databases, external_build.stdout
        commands = json.loads(databases[0].read_text())
        assert commands, databases[0]
        arguments = commands[0].get("arguments") or shlex.split(commands[0]["command"])
        assert not set(DEFAULT_FLAGS).intersection(arguments), arguments

    print(f"{'Clang' if is_clang else 'GCC'} {version}: "
          f"{sum(observed.values())}/36 default warning cases, "
          "6/6 strict cases, 3/3 valid controls")


if __name__ == "__main__":
    raise SystemExit(main())
