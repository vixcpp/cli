#!/usr/bin/env python3
"""Exercise copied owner examples through the CLI and supported C++20 compilers."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def run(args, work, env):
    result = subprocess.run(args, cwd=work, env=env, text=True,
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                            timeout=30, check=False)
    return result.returncode, result.stdout + result.stderr


def require(condition, message, output=""):
    if not condition:
        raise AssertionError(f"{message}\n{output}")


def main():
    cli = Path(sys.argv[1]).resolve(strict=True)
    fixtures = Path(__file__).with_name("fixtures") / "owner_diagnostics"
    names = ("error2.cpp", "no_type_named.cpp", "substitution_failure.cpp",
             "template_argument_mismatch.cpp", "dependent_typename.cpp")
    with tempfile.TemporaryDirectory(prefix="vix-owner-diagnostics-") as directory:
        work = Path(directory)
        for name in names:
            shutil.copy2(fixtures / name, work / name)
        env = dict(os.environ, HOME=str(work / "home"),
                   XDG_CACHE_HOME=str(work / "cache"),
                   XDG_CONFIG_HOME=str(work / "config"),
                   XDG_DATA_HOME=str(work / "data"))
        (work / "home").mkdir()
        expected = {
            "error2.cpp": "C1002",
            "no_type_named.cpp": "C4004",
            "substitution_failure.cpp": "C4003",
            "template_argument_mismatch.cpp": "C4001",
            "dependent_typename.cpp": "C4002",
        }
        for compiler in ("g++", "clang++"):
            executable = shutil.which(compiler)
            if executable is None:
                continue
            compiler_env = dict(env, CXX=executable)
            for name in names:
                status, output = run((str(cli), "run", name), work, compiler_env)
                require(status != 0, f"Vix accepted invalid C++20 example {name} with {compiler}", output)
                require(f"error[{expected[name]}]" in output,
                        f"Vix lost {compiler} classification for {name}", output)
                if name in ("error2.cpp", "no_type_named.cpp"):
                    require("Include the header that declares this name" not in output,
                            f"Vix guessed a missing header for {name}", output)
                if name == "no_type_named.cpp":
                    require(output.count("error[") == 2 and "error[C1002]" in output and
                            "related (compiler note):" in output,
                            f"Vix lost {compiler} instantiation context or an independent error", output)
                if name == "substitution_failure.cpp":
                    require("substitution fail" in output and
                            "related (compiler note):" in output,
                            f"Vix lost {compiler} substitution evidence", output)
                    if compiler == "g++":
                        require(output.count("error[") == 2 and "error[C4004]" in output and
                                "In substitution of" in output and "required from here" in output,
                                "Vix lost GCC substitution context or independent finding", output)
                if name == "template_argument_mismatch.cpp":
                    require("related (compiler note):" in output,
                            f"Vix lost {compiler} template-parameter note", output)
        (work / "missing_header.cpp").write_text(
            "#include <missing_vix_header_xyz>\nint main() { return 0; }\n")
        status, output = run((str(cli), "run", "missing_header.cpp"), work, env)
        require(status != 0 and "error[C1001]" in output and
                "missing_vix_header_xyz" in output,
                "Vix did not identify a compiler-reported missing include", output)
        (work / "independent_errors.cpp").write_text(
            "int main() { missing_a(); missing_b(); missing_c(); missing_d(); }\n")
        status, output = run((str(cli), "run", "independent_errors.cpp"), work, env)
        require(status != 0 and output.count("error[C1002]") == 4,
                "Vix suppressed independent compiler errors", output)
        negative_sources = {
            "ordinary_overload.cpp": "void f(int, int); void f(double, double); int main() { f(\"text\"); }\n",
            "argument_count.cpp": "template<class T, class U> struct Pair {}; Pair<int> value;\n",
            "ordinary_member.cpp": "struct Plain {}; Plain::missing value;\n",
        }
        for name, source in negative_sources.items():
            (work / name).write_text(source)
        (work / "invalid_member_type.cpp").write_text(
            "struct Item {};\n"
            "template<class T> struct Read { using type = typename T::value_type; };\n"
            "Read<Item>::type value;\n")
        (work / "unique_copy.cpp").write_text(
            "#include <memory>\n"
            "int main() { auto owner = std::make_unique<int>(3); auto copy = owner; }\n")
        for compiler in ("g++", "clang++"):
            executable = shutil.which(compiler)
            if executable is None:
                continue
            compiler_env = dict(env, CXX=executable)
            for name in negative_sources:
                status, output = run((str(cli), "run", name), work, compiler_env)
                require(status != 0 and "error[C4" not in output,
                        f"Vix inferred a template cause for {compiler} {name}", output)
            status, output = run((str(cli), "run", "ordinary_overload.cpp"), work, compiler_env)
            require(status != 0 and "error[C3001]" in output,
                    f"Vix lost ordinary overload classification for {compiler}", output)
            status, output = run((str(cli), "run", "invalid_member_type.cpp"), work, compiler_env)
            require(status != 0 and "error[C4004]" in output and
                    "related (compiler note):" in output,
                    f"Vix lost instantiated missing-type evidence for {compiler}", output)
            status, output = run((str(cli), "run", "unique_copy.cpp"), work, compiler_env)
            ownership_help = "= help: use std::move to transfer ownership or pass the std::unique_ptr by reference"
            expected_help_count = 1 if compiler == "g++" else 0
            require(status != 0 and output.count(ownership_help) == expected_help_count,
                    f"Vix overstated or lost unique_ptr copy evidence for {compiler}", output)
            for name in names:
                status, output = run((executable, "-std=c++20", "-fsyntax-only", name), work, env)
                require(status != 0 and ("error:" in output or "fatal error:" in output),
                        f"{compiler} did not confirm ill-formed C++20 source {name}", output)


if __name__ == "__main__":
    main()
