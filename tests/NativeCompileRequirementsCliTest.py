"""Typed compiler requirements preserve behavior and historical object reuse."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class CompileRequirements(unittest.TestCase):
    def test_interface_modes_cache_and_conflicting_requirements(self):
        tested = 0
        for compiler in (shutil.which("g++"), shutil.which("clang++")):
            if not compiler:
                continue
            tested += 1
            with self.subTest(compiler=compiler), tempfile.TemporaryDirectory(prefix="vix-compile-cli-") as temporary:
                root = Path(temporary)
                environment = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                    HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                    VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
                environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)
                (root / "main.cpp").write_text('#include <cstdio>\nint main(){\n#if defined(__EXCEPTIONS) && defined(__GXX_RTTI)\nstd::puts("on");\n#elif !defined(__EXCEPTIONS) && !defined(__GXX_RTTI)\nstd::puts("off");\n#else\nreturn 2;\n#endif\n}\n')
                manifest = root / "vix.toml"
                base = ('format=2\n[project]\nname="compile-options"\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\nuses={private=["api"]}\n'
                    '[[targets]]\nname="api"\nkind="interface"\n')

                def command(*arguments, expected=0):
                    p = subprocess.run([VIX, *arguments], cwd=root, env=environment,
                        capture_output=True, text=True, timeout=120)
                    self.assertEqual(p.returncode, expected, p.stdout + p.stderr)
                    return p.stdout + p.stderr

                for step, enabled in enumerate((False, True, False)):
                    value = "true" if enabled else "false"
                    manifest.write_text(base + 'compile={interface={exceptions=' + value + ',rtti=' + value + '}}\n'
                        '[[tests]]\nname="consumer"\ntarget="app"\n')
                    output = command("build", "-r", "--verbose")
                    if step == 2:
                        self.assertNotIn("Compiling ", output)
                        self.assertIn("Linking ", output)
                    self.assertIn(("on" if enabled else "off") + "\n", command("run", "app", "-r", "--diagnostics=off"))
                    self.assertIn("consumer", command("test", "--list"))
                    command("test", "-r", "--diagnostics=off")
                    warm = command("build", "-r")
                    self.assertIn("Up to date", warm)
                    self.assertNotIn("Compiling ", warm)
                    self.assertNotIn("Linking ", warm)
                binary = next((root / ".vix/build").glob("*/backend/app"))
                digest = hashlib.sha256(binary.read_bytes()).hexdigest()
                manifest.write_text(base.replace('uses={private=["api"]}', 'uses={private=["api"]}\ncompile={private={exceptions=true}}') +
                    'compile={interface={exceptions=false}}\n')
                rejected = command("build", "-r", expected=2)
                self.assertIn("incompatible native compile requirement 'exceptions'", rejected)
                self.assertEqual(hashlib.sha256(binary.read_bytes()).hexdigest(), digest)
                manifest.write_text(base + 'compile={interface={exceptions=false,rtti=false}}\n')
                self.assertIn("off\n", command("run", "app", "-r", "--diagnostics=off"))
                environment["VIX_NATIVE_ENGINE_PLANNER"] = "0"
                unsupported = command("build", "-r", expected=2)
                self.assertIn("format 2", unsupported)
        self.assertGreater(tested, 0, "qualification requires GCC or Clang")


if __name__ == "__main__":
    unittest.main()
