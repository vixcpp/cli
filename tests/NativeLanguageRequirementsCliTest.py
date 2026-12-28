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
