"""Language usage requirements agree between native and CMake compatibility paths."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class LanguageRequirements(unittest.TestCase):
    def test_c_minima_and_workspace_owner_defaults(self):
        tested = 0
        for compiler in (shutil.which("gcc"), shutil.which("clang")):
            if not compiler:
                continue
            tested += 1
            with self.subTest(compiler=compiler), tempfile.TemporaryDirectory(prefix="vix-c-minimum-cli-") as temporary:
                root = Path(temporary)
                env = dict(os.environ, CC=compiler, CXX="/vix-cxx-must-not-be-used", CFLAGS="", CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                    HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                    VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
                env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
                manifest = root / "vix.toml"
                (root / "main.c").write_text('#include <stdio.h>\nint main(void){printf("%ld\\n",(long)__STDC_VERSION__);}\n')
                def command(*arguments):
                    result = subprocess.run([VIX, *arguments], cwd=root, env=env,
                        capture_output=True, text=True, timeout=60)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    return result.stdout + result.stderr
                for index, (standard, expected) in enumerate((("11", "201112"), ("17", "201710"), ("11", "201112"))):
                    manifest.write_text('format=2\n[project]\nname="c-minimum"\nc-standard="c99"\n'
                        '[[targets]]\nname="api"\nkind="interface"\nc-standard="c' + standard + '"\n'
                        '[[targets]]\nname="app"\nkind="executable"\nsources=["main.c"]\nuses={private=["api"]}\n'
                        '[[tests]]\nname="consumer"\ntarget="app"\n')
                    build = command("build", "-r", "--verbose")
                    self.assertIn("target standard: app C" + standard, build)
                    if index == 2:
                        self.assertNotIn("Compiling ", build)
                        self.assertIn("Linking ", build)
                    self.assertIn(expected + "\n", command("run", "app", "-r", "--diagnostics=off"))
                    self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                    self.assertIn("Up to date", command("build", "-r"))
                member = root / "member"
                member.mkdir()
                for name in ("vix.toml", "main.c"):
                    (root / name).replace(member / name)
                manifest.write_text('format=2\n[project]\nname="c-workspace"\nc-standard="c17"\n'
                    '[[workspace.members]]\nname="member"\npath="member"\n')
                self.assertIn("201112\n", command("run", "member::app", "-r", "--diagnostics=off"))
                self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                self.assertIn("Up to date", command("build", "-r"))
        self.assertGreater(tested, 0, "qualification requires a C compiler")

    def test_defaults_transitive_interface_and_historical_modes(self):
        tested = 0
        for compiler in (shutil.which("g++"), shutil.which("clang++")):
            if not compiler:
                continue
            tested += 1
            for backend in ("1", "0"):
                with self.subTest(compiler=compiler, backend=backend), tempfile.TemporaryDirectory(prefix="vix-language-cli-") as temporary:
                    root = Path(temporary)
                    environment = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                        HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                        VIX_NATIVE_ENGINE_PLANNER=backend, VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"),
                        DEBUGINFOD_URLS="", NO_COLOR="1")
                    manifest = root / "vix.toml"
                    (root / "main.cpp").write_text('#include <cstdio>\n#include <span>\nint main(){int a[]={41};std::puts(__cplusplus>202002L ? "23" : "20");return std::span{a}[0]!=41;}\n')

                    def command(*arguments):
                        p = subprocess.run([VIX, *arguments], cwd=root, env=environment,
                            capture_output=True, text=True, timeout=120)
                        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                        return p.stdout + p.stderr

                    # No explicit standard: both backends must provide C++20.
                    manifest.write_text('format=1\n[project]\nname="language"\n[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n')
                    self.assertIn("20\n", command("run", "app", "-r", "--diagnostics=off"))
                    for standard in ("23", "20", "23"):
                        manifest.write_text('format=1\n[project]\nname="language"\n'
                            '[[targets]]\nname="api"\nkind="interface"\ncxx-standard="c++' + standard + '"\n'
                            '[[targets]]\nname="relay"\nkind="interface"\nuses={interface=["api"]}\n'
                            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\nuses={private=["relay"]}\n'
                            '[[tests]]\nname="consumer"\ntarget="app"\n')
                        self.assertIn(standard + "\n", command("run", "app", "-r", "--diagnostics=off"))
                        if backend == "1":
                            self.assertIn("target standard: app C++" + standard, command("build", "-r", "--verbose"))
                        command("test", "-r", "--diagnostics=off")
                        warm = command("build", "-r")
                        if backend == "1":
                            self.assertIn("Up to date", warm)
                            self.assertNotIn("Compiling ", warm)
                            self.assertNotIn("Linking ", warm)
        self.assertGreater(tested, 0, "qualification requires GCC or Clang")


if __name__ == "__main__":
    unittest.main()
