"""Platform source selection preserves C/C++ tool choice and cached linkage."""
import os
from pathlib import Path
import shutil
import signal
import time
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class SourceGroups(unittest.TestCase):
    def test_declared_nonstandard_source_and_template_restart_dev(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "qualification requires a native compiler")
        with tempfile.TemporaryDirectory(prefix="vix-source-dev-") as temporary:
            root = Path(temporary)
            env = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
            env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            (root / "vix.toml").write_text(
                'format=2\n[project]\nname="declared-dev-inputs"\n[[targets]]\n'
                'name="app"\nkind="executable"\nlanguage="c++"\nsources=["main.cpp"]\n'
                '[[targets.source-groups]]\nsources=["provider.unit"]\nwhen={os=["linux"]}\n'
                '[[targets.configured-headers]]\ninput="settings.in"\noutput="settings.hpp"\nvisibility="private"\n')
            (root / "settings.in").write_text('#define BASE 40\n')
            (root / "provider.unit").write_text('int part(){return 1;}\n')
            (root / "main.cpp").write_text(
                '#include <cstdio>\n#include <chrono>\n#include <thread>\n#include "settings.hpp"\n'
                'int part();int main(){std::printf("DECLARED_VALUE=%d\\n",BASE+part());'
                'std::fflush(stdout);for(;;)std::this_thread::sleep_for(std::chrono::milliseconds(10));}\n')
            stdout, stderr = root / "dev.out", root / "dev.err"
            with stdout.open("w") as out, stderr.open("w") as err:
                child = subprocess.Popen([VIX, "dev", "app", "--diagnostics=off"],
                    cwd=root, env=env, stdout=out, stderr=err)
                def observe(value):
                    deadline = time.monotonic() + 15
                    while time.monotonic() < deadline:
                        self.assertIsNone(child.poll(), stdout.read_text() + stderr.read_text())
                        if "DECLARED_VALUE=" + str(value) + "\n" in stdout.read_text():
                            return
                        time.sleep(0.025)
                    self.fail("declared input did not restart dev: " + stdout.read_text() + stderr.read_text())
                try:
                    observe(41)
                    (root / "settings.in").write_text('#define BASE 41\n')
                    observe(42)
                    (root / "provider.unit").write_text('int part(){return 2;}\n')
                    observe(43)
                    child.send_signal(signal.SIGINT)
                    self.assertEqual(child.wait(timeout=5), 0)
                finally:
                    if child.poll() is None:
                        child.terminate()
                        child.wait(timeout=5)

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
