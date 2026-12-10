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
            "error2.cpp": ("error[C1002]", "has not been declared"),
            "no_type_named.cpp": ("not a class, struct, or union type", "error[C1002]"),
            "substitution_failure.cpp": ("error[C3001]", "template argument deduction/substitution failed"),
            "template_argument_mismatch.cpp": ("type/value mismatch", "expected a constant of type"),
            "dependent_typename.cpp": ("need", "typename"),
        }
        for name in names:
            status, output = run((str(cli), "run", name), work, env)
            require(status != 0, f"Vix accepted invalid C++20 example {name}", output)
            for fragment in expected[name]:
                require(fragment in output, f"Vix lost compiler evidence for {name}: {fragment}", output)
            if name in ("error2.cpp", "no_type_named.cpp"):
                require("Include the header that declares this name" not in output,
                        f"Vix guessed a missing header for {name}", output)
            if name == "no_type_named.cpp":
                require(output.count("error[") == 2 and
                        "related (compiler note): In instantiation of" in output and
                        "related (compiler note): required from here" in output and
                        f"{name}:11:19" in output,
                        "Vix lost GCC template context or an independent error", output)
            if name == "substitution_failure.cpp":
                require(output.count("error[") == 2 and
                        "related (compiler note): In substitution of" in output and
                        "related (compiler note): required from here" in output,
                        "Vix lost substitution context or an independent error", output)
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
        for compiler in ("g++", "clang++"):
            executable = shutil.which(compiler)
            if executable is None:
                continue
            for name in names:
                status, output = run((executable, "-std=c++20", "-fsyntax-only", name), work, env)
                require(status != 0 and ("error:" in output or "fatal error:" in output),
                        f"{compiler} did not confirm ill-formed C++20 source {name}", output)


if __name__ == "__main__":
    main()
