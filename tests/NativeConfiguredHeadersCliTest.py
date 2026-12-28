"""Configured headers are explicit native inputs, including workspace members."""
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
class ConfiguredHeaders(unittest.TestCase):
    def test_sources_cache_and_workspace(self):
        tested = 0
        for compiler in (shutil.which("g++"), shutil.which("clang++")):
            if not compiler:
                continue
            tested += 1
            with self.subTest(compiler=compiler), tempfile.TemporaryDirectory(prefix="vix-configured-cli-") as temporary:
                root = Path(temporary)
                env = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                    HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                    VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
                env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
                manifest = root / "vix.toml"
                base = ('format=2\n[project]\nname="configured-cli"\n'
                    '[[targets]]\nname="config"\nkind="interface"\n'
                    '[[targets.configured-headers]]\ninput="config.in"\noutput="public/value.hpp"\n'
                    'visibility="interface"\nvalues={VALUE="41"}\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                    'uses={private=["config"]}\n[[tests]]\nname="consumer"\ntarget="app"\n')
                manifest.write_text(base)
                template = root / "config.in"
                original = '#pragma once\ninline constexpr int value=@VALUE@;\n'
                template.write_text(original)
                (root / "main.cpp").write_text('#include <public/value.hpp>\n#include <cstdio>\nint main(){std::printf("%d\\n",value);}\n')

                def command(*arguments, expected=0):
                    result = subprocess.run([VIX, *arguments], cwd=root, env=env,
                        capture_output=True, text=True, timeout=60)
                    self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                    return result.stdout + result.stderr

                configured = command("build", "config", "-r")
                self.assertNotIn("Up to date", configured, "fresh interface configuration was reported as no work")
                self.assertIn("Up to date", command("build", "config", "-r"))
                for step, value in enumerate((41, 42, 41)):
                    manifest.write_text(base.replace('VALUE="41"', 'VALUE="' + str(value) + '"'))
                    built = command("build", "-r", "--verbose")
                    if step == 2:
                        self.assertNotIn("Compiling ", built)
                        self.assertIn("Linking ", built)
                    self.assertIn(str(value) + "\n", command("run", "app", "-r", "--diagnostics=off"))
                    self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                    executable = next((root / ".vix/build").glob("*/backend/app"))
                    header = next(executable.parent.rglob("value.hpp"))
                    previous = header.stat().st_mtime_ns
                    warm = command("build", "-r")
                    self.assertIn("Up to date", warm)
                    self.assertEqual(header.stat().st_mtime_ns, previous)
                binary = next((root / ".vix/build").glob("*/backend/app"))
                digest = hashlib.sha256(binary.read_bytes()).hexdigest()
                template.write_text('@UNDECLARED@\n')
                self.assertIn("undeclared value", command("build", "-r", expected=2))
                self.assertEqual(hashlib.sha256(binary.read_bytes()).hexdigest(), digest)
                template.write_text(original)
                self.assertIn("41\n", command("run", "app", "-r", "--diagnostics=off"))
                member = root / "member"
                member.mkdir()
                for name in ("vix.toml", "main.cpp", "config.in"):
                    (root / name).replace(member / name)
                manifest.write_text('format=2\n[project]\nname="workspace-configuration"\n'
                    '[[workspace.members]]\nname="member"\npath="member"\n')
                self.assertIn("41\n", command("run", "member::app", "-r", "--diagnostics=off"))
                self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                self.assertIn("Up to date", command("build", "-r"))
                self.assertEqual((member / "config.in").read_text(), original)
                self.assertFalse((member / "public").exists(), "generated headers contaminated source directories")
        self.assertGreater(tested, 0, "qualification requires GCC or Clang")


if __name__ == "__main__":
    unittest.main()
