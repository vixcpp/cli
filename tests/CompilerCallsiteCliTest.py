#!/usr/bin/env python3
"""Compiler-reported library instantiation calls remain user-facing evidence."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def compile_failure(cli, project, compiler, *flags, verbose=False):
    command = [str(cli), "build", "main.cpp", *flags, "-o", "app"]
    if verbose:
        command.append("--verbose")
    result = subprocess.run(command, cwd=project,
                            env=dict(os.environ, CXX=compiler, NO_COLOR="1"),
                            capture_output=True, text=True, timeout=30)
    assert result.returncode != 0, (command, result.stdout, result.stderr)
    return result.stderr


def first_location(output):
    return next(line.strip() for line in output.splitlines()
                if line.lstrip().startswith("--> "))


def main():
    cli = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory(prefix="vix-callsite-") as temporary:
        root = Path(temporary)
        external = root / "external"
        external.mkdir()
        (external / "library.hpp").write_text(
            '#pragma once\n'
            'template<class T> void accept(const T&) { '
            'static_assert(sizeof(T) == 0, "library rejects this type"); }\n'
        )
        for name in ("g++", "clang++"):
            compiler = shutil.which(name)
            if not compiler:
                continue
            project = root / name
            project.mkdir()
            (project / "main.cpp").write_text(
                '#include <library.hpp>\n'
                'struct Thing {};\n'
                'int main() { Thing value; accept(value); }\n'
            )
            flags = ("-c=-I" + str(external),)
            normal = compile_failure(cli, project, compiler, *flags)
            assert first_location(normal).startswith("--> main.cpp:3:"), normal
            assert "3 | int main() { Thing value; accept(value); }" in normal, normal
            after_excerpt = normal.split("3 | int main() { Thing value; accept(value); }")[1].splitlines()
            assert len(after_excerpt) > 1 and "|" in after_excerpt[1] and "^" in after_excerpt[1], normal
            assert "library rejects this type" in normal, normal
            assert str(external / "library.hpp") in normal, normal
            assert "compiler reported error here" in normal, normal
            verbose = compile_failure(cli, project, compiler, *flags, verbose=True)
            assert "main.cpp:3:" in first_location(verbose), verbose
            assert str(external / "library.hpp") in verbose, verbose
            assert "instantiation" in verbose.lower(), verbose
            assert "= provenance: compiler note" in verbose, verbose
            if name == "g++":
                assert "required from here" in verbose and \
                    "required from here" not in normal, (normal, verbose)
                assert "Source excerpt was read from the project file after compilation" in verbose, verbose

            multiple = root / (name + "-multiple")
            multiple.mkdir()
            (multiple / "main.cpp").write_text(
                '#include <library.hpp>\n'
                'struct Thing {}; struct Other {};\n'
                'int main() { Thing first; accept(first); '
                'Other second; accept(second); }\n'
            )
            distinct = compile_failure(cli, multiple, compiler, *flags)
            assert distinct.count("error[C0000]:") == 2, distinct
            assert distinct.count("--> main.cpp:3:") == 2, distinct

            # An error in this project's own header stays at its real source.
            owned = root / (name + "-owned")
            owned.mkdir()
            (owned / "user.hpp").write_text(
                '#pragma once\n'
                'template<class T> void own(const T&) { '
                'static_assert(sizeof(T) == 0, "own template error"); }\n'
            )
            (owned / "main.cpp").write_text(
                '#include "user.hpp"\n'
                'int main() { own(1); }\n'
            )
            local = compile_failure(cli, owned, compiler)
            assert first_location(local).startswith("--> user.hpp:2:"), local

            (external / "broken.hpp").write_text(
                '#pragma once\ninline int broken() { return missing_name; }\n'
            )
            no_call = root / (name + "-no-call-note")
            no_call.mkdir()
            (no_call / "main.cpp").write_text(
                '#include <broken.hpp>\nint main() { return broken(); }\n'
            )
            unsupported = compile_failure(cli, no_call, compiler, *flags)
            assert str(external / "broken.hpp") in first_location(unsupported), unsupported
            assert "2 | int main() { return broken(); }" not in unsupported, unsupported

            constraints = root / (name + "-constraints")
            constraints.mkdir()
            (constraints / "main.cpp").write_text(
                'template<class T> concept HasValue = requires(T item) { item.value(); };\n'
                'template<HasValue T> void constrained(T) {}\n'
                'int main() { constrained(1); }\n'
            )
            constrained = compile_failure(cli, constraints, compiler)
            assert first_location(constrained).startswith("--> main.cpp:3:"), constrained
            assert "constraint" in constrained.lower() or "matching" in constrained.lower(), constrained

            overload = root / (name + "-overload")
            overload.mkdir()
            (overload / "main.cpp").write_text(
                'void selected(int);\n'
                'int main() { selected("text"); }\n'
            )
            selected = compile_failure(cli, overload, compiler)
            assert first_location(selected).startswith("--> main.cpp:2:"), selected

            native = root / (name + "-native")
            native.mkdir()
            (native / "vix.toml").write_text(
                'format = 1\n[project]\nname = "callsite"\n'
                'cxx-standard = "c++20"\n'
                '[[targets]]\nname = "app"\nkind = "executable"\n'
                'sources = ["main.cpp"]\n'
            )
            (native / "main.cpp").write_text(
                '#include "' + str(external / "library.hpp") + '"\n'
                'struct Thing {};\n'
                'int main() { Thing value; accept(value); }\n'
            )
            outside = subprocess.run([str(cli), "build", "--dir", str(native)],
                                     cwd=root,
                                     env=dict(os.environ, CXX=compiler, NO_COLOR="1"),
                                     capture_output=True, text=True, timeout=30)
            assert outside.returncode != 0, (outside.stdout, outside.stderr)
            assert "main.cpp:3:" in first_location(outside.stderr), outside.stderr
            assert "3 | int main() { Thing value; accept(value); }" in outside.stderr, outside.stderr

            # When run inside the Vix root, exercise the real public Standard
            # header that originally exposed the missing call-site location.
            standard = Path(__file__).resolve().parents[3] / "standard" / "include"
            if (standard / "vix" / "Print.hpp").is_file():
                sdk = root / (name + "-standard")
                sdk.mkdir()
                (sdk / "main.cpp").write_text(
                    '#include <vix/Print.hpp>\n'
                    'struct User { int age; };\n'
                    'int main() { User user{10}; vix::print("User: ", user); }\n'
                )
                actual = compile_failure(cli, sdk, compiler,
                                         "-c=-I" + str(standard))
                assert first_location(actual).startswith("--> main.cpp:3:"), actual
                assert '3 | int main() { User user{10}; vix::print("User: ", user); }' in actual, actual
                assert "vix::print does not support this type" in actual, actual
                assert "Print.hpp" in actual and "compiler reported error here" in actual, actual


if __name__ == "__main__":
    main()
