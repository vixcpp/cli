"""Compiler dependency rules preserve path colons and escaped whitespace."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class NativeDependencyPaths(unittest.TestCase):
    def test_compiler_rules_and_cached_header_transitions(self):
        compilers = [(shutil.which("g++"), shutil.which("gcc")),
                     (shutil.which("clang++"), shutil.which("clang"))]
        tested = 0
        for cxx, cc in compilers:
            if not cxx or not cc:
                continue
            tested += 1
            for profile in ((), ("-r",)):
                with self.subTest(compiler=cxx, profile=profile), tempfile.TemporaryDirectory(
                        prefix="vix-dependency-paths-") as temporary:
                    base = Path(temporary)
                    root = base / "project: with spaces"
                    root.mkdir()
                    environment = dict(os.environ, HOME=str(base / "home"),
                        XDG_CACHE_HOME=str(base / "cache"), CXX=cxx, CC=cc, NO_COLOR="1",
                        VIX_SELECTED_SDK_PREFIX=str(base / "no-sdk"), DEBUGINFOD_URLS="")
                    environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)
                    (root / "vix.toml").write_text('format=2\n[project]\nname="paths"\n'
                        '[[targets]]\nname="app"\nkind="executable"\n'
                        'sources=["main source.cpp"]\n[[tests]]\nname="checks"\ntarget="app"\n')
                    (root / "main source.cpp").write_text('#include <cstdio>\n'
                        '#include "header value.hpp"\nint main(){std::printf("%d\\n",value);}\n')
                    header = root / "header value.hpp"
                    header.write_text("constexpr int value=41;\n")
                    original = header.stat()

                    def command(*arguments):
                        result = subprocess.run([VIX, *arguments], cwd=root, env=environment,
                                                capture_output=True, text=True, timeout=90)
                        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                        return result.stdout + result.stderr

                    def value(expected):
                        outputs = list((root / ".vix/build").glob("*/backend/app"))
                        self.assertEqual(len(outputs), 1)
                        result = subprocess.run([str(outputs[0])], cwd=root, env=environment,
                                                capture_output=True, text=True, timeout=10)
                        self.assertEqual((result.returncode, result.stdout), (0, f"{expected}\n"))

                    command("build", "app", *profile)
                    value(41)
                    self.assertIn("Up to date", command("build", "app", *profile))
                    for expected in (42, 41, 42):
                        header.write_text(f"constexpr int value={expected};\n")
                        os.utime(header, ns=(original.st_atime_ns, original.st_mtime_ns))
                        rebuilt = command("build", "app", *profile)
                        self.assertIn("Linking app", rebuilt)
                        if expected == 41:
                            self.assertNotIn("Compiling ", rebuilt)
                        value(expected)
                        self.assertIn("Up to date", command("build", "app", *profile))
                    command("test", *profile, "--diagnostics=off")
        self.assertGreater(tested, 0, "qualification requires a native GCC or Clang toolchain")


if __name__ == "__main__":
    unittest.main()
