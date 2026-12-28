"""Platform source selection preserves C/C++ tool choice and cached linkage."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class SourceGroups(unittest.TestCase):
    def test_native_platform_sources_and_workspace(self):
        tested = 0
        for compiler, c_compiler in ((shutil.which("g++"), shutil.which("gcc")),
                (shutil.which("clang++"), shutil.which("clang"))):
            if not compiler or not c_compiler:
                continue
            tested += 1
            with self.subTest(compiler=compiler), tempfile.TemporaryDirectory(prefix="vix-source-groups-cli-") as temporary:
                root = Path(temporary)
                env = dict(os.environ, CXX=compiler, CC=c_compiler, CFLAGS="", CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                    HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                    VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
                env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
                manifest = root / "vix.toml"
                base = ('format=2\n[project]\nname="source-groups"\nc-standard="c11"\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                    '[[targets.source-groups]]\nsources=["value.c"]\nwhen={os=["linux"]}\n'
                    '[[targets.source-groups]]\nsources=["missing-windows.cpp"]\nwhen={os=["windows"]}\n'
                    '[[tests]]\nname="consumer"\ntarget="app"\n')
                manifest.write_text(base)
                (root / "main.cpp").write_text('#include <cstdio>\nextern "C" int value(void);int main(){std::printf("%d\\n",value());}\n')
                source = root / "value.c"
                source.write_text('int value(void){return 41;}\n')
                date = source.stat()

                def command(*arguments, expected=0):
                    result = subprocess.run([VIX, *arguments], cwd=root, env=env,
                        capture_output=True, text=True, timeout=60)
                    self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                    return result.stdout + result.stderr

                for index, value in enumerate((41, 42, 41)):
                    source.write_text('int value(void){return ' + str(value) + ';}\n')
                    os.utime(source, ns=(date.st_atime_ns, date.st_mtime_ns))
                    output = command("build", "-r", "--verbose")
                    if index == 2:
                        self.assertNotIn("Compiling ", output)
                        self.assertIn("Linking ", output)
                    self.assertIn(str(value) + "\n", command("run", "app", "-r", "--diagnostics=off"))
                    self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                    self.assertIn("Up to date", command("build", "-r"))
                # An active missing source must fail for that reason, while the
                # unavailable Windows branch above required no source file.
                manifest.write_text(base.replace('when={os=["linux"]}', 'when={os=["windows"]}').replace(
                    'when={os=["windows"]}\n[[tests]]', 'when={os=["linux"]}\n[[tests]]'))
                self.assertIn("source file does not exist", command("build", "-r", expected=2))
                manifest.write_text(base)
                member = root / "member"
                member.mkdir()
                for name in ("vix.toml", "main.cpp", "value.c"):
                    (root / name).replace(member / name)
                manifest.write_text('format=2\n[project]\nname="source-workspace"\n'
                    '[[workspace.members]]\nname="member"\npath="member"\n')
                self.assertIn("41\n", command("run", "member::app", "-r", "--diagnostics=off"))
                self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                self.assertIn("Up to date", command("build", "-r"))
                env["VIX_NATIVE_ENGINE_PLANNER"] = "0"
                self.assertIn("format 2", command("build", "-r", expected=2))
        self.assertGreater(tested, 0, "qualification requires GCC or Clang")


if __name__ == "__main__":
    unittest.main()
