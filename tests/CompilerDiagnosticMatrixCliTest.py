#!/usr/bin/env python3
"""Compare representative compiler and linker failures with Vix diagnostics."""

import argparse
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


CASES = {
    "01-missing-semicolon": "int main() { int value = 1 return value; }\n",
    "02-missing-brace": "int main() { return 0;\n",
    "03-missing-parenthesis": "int main() { if (true { return 0; } }\n",
    "04-undeclared-name": "int main() { return missing_name; }\n",
    "05-unknown-type": "UnknownType value; int main() { return 0; }\n",
    "06-invalid-conversion": "int main() { const char* text = \"x\"; int value = text; return value; }\n",
    "07-const-assignment": "int main() { const int value = 1; value = 2; return value; }\n",
    "08-narrowing": "int main() { int value{1.5}; return value; }\n",
    "09-wrong-argument-count": "void call(int); int main() { call(); }\n",
    "10-invalid-overload-conversion": "void call(int); int main() { call(\"x\"); }\n",
    "11-ambiguous-overload": "void call(long); void call(double); int main() { call(1); }\n",
    "12-private-member": "class Item { int hidden = 1; }; int main() { Item item; return item.hidden; }\n",
    "13-deleted-function": "struct Item { Item() = default; Item(const Item&) = delete; }; int main() { Item a; Item b(a); }\n",
    "14-invalid-override": "struct Base { virtual void run() {} }; struct Child : Base { void run(int) override {} }; int main() {}\n",
    "15-static-assert": "static_assert(sizeof(int) == 0, \"expected failure\"); int main() {}\n",
    "16-concept": "#include <concepts>\ntemplate<std::integral T> void call(T) {}\nint main() { call(1.5); }\n",
    "17-template-instantiation": "template<class T> int call(T value) { return value.missing; }\nint main() { return call(1); }\n",
    "18-nested-template": "template<class T> struct Read { using type = typename T::missing; };\ntemplate<class T> int call() { typename Read<T>::type value{}; return value; }\nint main() { return call<int>(); }\n",
    "19-noncopyable-container": "#include <memory>\n#include <vector>\nint main() { std::vector<std::unique_ptr<int>> values; auto value = std::make_unique<int>(1); values.push_back(value); }\n",
    "20-tuple-index": "#include <tuple>\nint main() { auto value = std::tuple{1}; return std::get<2>(value); }\n",
    "21-missing-header": "#include <missing_vix_770_header.hpp>\nint main() {}\n",
    "22-user-header": "#include \"broken.hpp\"\nint main() { return broken(); }\n",
    "23-preprocessor-error": "#error deliberate_fixture_failure\nint main() {}\n",
    "24-independent-errors": "int main() { missing_first(); missing_second(); return 0; }\n",
    "25-unsupported-print": "#include <vix/Print.hpp>\nstruct Custom {};\nint main() { vix::print(Custom{}); }\n",
    "26-undefined-reference": "int unresolved(); int main() { return unresolved(); }\n",
    "27-missing-main": "int utility() { return 1; }\n",
    "28-one-tu-redefinition": "int repeated() { return 1; } int repeated() { return 2; } int main() { return repeated(); }\n",
    "29-space-path": "int main() { return missing_from_space_path; }\n",
    "30-utf8-line": "int main() { int café = 1; return café + inconnu; }\n",
    "31-valid-ordinary": "int main() { return 0; }\n",
    "32-valid-concept": "#include <concepts>\ntemplate<std::integral T> int same(T value) { return value; }\nint main() { return same(1) - 1; }\n",
    "33-valid-print": "#include <vix/Print.hpp>\nint main() { return vix::print(\"hello\") ? 0 : 1; }\n",
}

EXPECTED_PRIMARY_CODES = (
    "C2001", "C2001", "C2001", "C1002", "C1003", "C2002", "C2003",
    "C2002", "C3001", None, "C3002", "C3003", "C3004", "C3005",
    "C2004", "C4005", "C3006", "C4004", "C4003", "C2004", "C1001",
    "C1002", "C2005", "C1002", "C2004", "L1001", "L1001", "C2006",
    "C1002", "C1002",
)


def invoke(argv, cwd, env):
    result = subprocess.run(argv, cwd=cwd, env=env, text=True,
                            capture_output=True, timeout=45)
    return {"status": result.returncode, "stdout": result.stdout,
            "stderr": result.stderr, "argv": argv}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    parser.add_argument("--compiler", default=os.environ.get("VIX_CLI_TEST_COMPILER", "g++"))
    args = parser.parse_args()
    compiler = shutil.which(args.compiler)
    assert compiler, f"requested compiler is unavailable: {args.compiler}"
    sdk = os.environ.get("VIX_SELECTED_SDK_PREFIX")
    assert sdk and (Path(sdk) / "include/vix/Print.hpp").is_file(), (
        "a selected SDK with vix/Print.hpp is required for the diagnostic matrix"
    )
    env = os.environ.copy()
    env.update(CXX=compiler, CMAKE_PREFIX_PATH=sdk,
               NO_COLOR="1", CCACHE_DISABLE="1")
    with tempfile.TemporaryDirectory(prefix="vix-compiler-diagnostics-") as temp:
        root = Path(temp)
        for index, (name, source) in enumerate(CASES.items(), 1):
            directory = root / name
            directory.mkdir()
            source_name = "file with spaces.cpp" if index == 29 else "main.cpp"
            (directory / source_name).write_text(source)
            if index == 22:
                (directory / "broken.hpp").write_text(
                    "inline int broken() { return unknown_in_header; }\n")
            raw = invoke([compiler, "-std=c++20", "-fdiagnostics-color=never",
                          "-I", str(Path(sdk) / "include"), "-pthread",
                          source_name, "-o", "raw-app"], directory, env)
            vix = invoke([str(args.cli), source_name, "--diagnostics=off"], directory, env)
            valid = index >= 31
            assert (raw["status"] == 0) == valid, (name, raw)
            assert (vix["status"] == 0) == valid, (name, vix)
            assert bool(re.search(r"error\[[A-Z][0-9]+\]", vix["stderr"])) != valid, (
                name, vix)
            if not valid:
                assert raw["stderr"] and vix["stderr"], (name, raw, vix)
                codes = re.findall(r"error\[([A-Z][0-9]+)\]", vix["stderr"])
                expected = EXPECTED_PRIMARY_CODES[index - 1]
                if expected is not None:
                    assert codes[0] == expected, (name, codes, vix)
                if index == 10:
                    assert codes[0] in ("C2002", "C3001"), (name, codes, vix)
            if index == 22:
                assert "broken.hpp:" in vix["stderr"], vix
            if index == 16:
                assert "candidate" in vix["stderr"] and (
                    "constraints not satisfied" in vix["stderr"] or
                    "does not satisfy" in vix["stderr"]), vix
            if index == 17:
                assert "instantiation" in vix["stderr"].lower(), vix
            if index == 24:
                assert vix["stderr"].count("error[C1002]") == 2, vix
            if index == 29:
                assert "file with spaces.cpp:" in vix["stderr"], vix
            if index == 30:
                assert "café" in vix["stderr"] and "main.cpp:1:" in vix["stderr"], vix
        duplicate = root / "duplicate-symbol"
        duplicate.mkdir()
        (duplicate / "main.cpp").write_text(
            "int duplicate_symbol_fixture() { return 0; }\n"
            "int main() { return duplicate_symbol_fixture(); }\n"
        )
        (duplicate / "other.cpp").write_text(
            "int duplicate_symbol_fixture() { return 1; }\n"
        )
        (duplicate / "vix.toml").write_text(
            'format = 1\n[project]\nname = "duplicate-symbol"\n'
            '[[targets]]\nname = "app"\nkind = "executable"\n'
            'sources = ["main.cpp", "other.cpp"]\n'
        )
        raw_duplicate = invoke([compiler, "-std=c++20", "main.cpp", "other.cpp",
                                "-o", "raw-app"], duplicate, env)
        vix_duplicate = invoke([str(args.cli), "build"], duplicate, env)
        assert raw_duplicate["status"] != 0 and vix_duplicate["status"] != 0, (
            raw_duplicate, vix_duplicate)
        assert "error[L2001]" in vix_duplicate["stderr"], vix_duplicate
        assert "duplicate_symbol_fixture" in vix_duplicate["stderr"], vix_duplicate
        print(f"{compiler}: 30/30 rejected, 3/3 valid controls, 33/33 status parity")


if __name__ == "__main__":
    main()
