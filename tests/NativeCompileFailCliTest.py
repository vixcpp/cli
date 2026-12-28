"""Negative native tests require fresh compiler rejection and source evidence."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class CompileFail(unittest.TestCase):
    def test_compiler_rejection_and_runnable_tests(self):
        tested = 0
        for compiler in (shutil.which("g++"), shutil.which("clang++")):
            if not compiler:
                continue
            tested += 1
            with self.subTest(compiler=compiler), tempfile.TemporaryDirectory(prefix="vix-negative-cli-") as temporary:
                root = Path(temporary)
                log = root / "compiler-checks.log"
                wrapper = root / "compiler"
                wrapper.write_text("#!" + sys.executable + "\n" +
                    "import os,sys,time,signal\n" +
                    "if '-fsyntax-only' in sys.argv:\n" +
                    " with open(" + repr(str(log)) + ",'a') as stream: stream.write('check\\n')\n" +
                    " if os.environ.get('VIX_CHECK_MODE')=='hang': time.sleep(30)\n" +
                    " if os.environ.get('VIX_CHECK_MODE')=='signal':\n" +
                    "  print('negative.cpp:1:1: error: vix_negative_marker',file=sys.stderr,flush=True)\n" +
                    "  os.kill(os.getpid(),signal.SIGTERM)\n" +
                    "os.execv(" + repr(compiler) + ", [" + repr(compiler) + "]+sys.argv[1:])\n")
                wrapper.chmod(0o700)
                env = dict(os.environ, CXX=str(wrapper), CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                    HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                    VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
                env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
                manifest = root / "vix.toml"
                ordinary = ('format=2\n[project]\nname="negative-tests"\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                    '[[targets]]\nname="negative"\nkind="executable"\ndefault-build=false\nsources=["negative.cpp"]\n')
                tests = ('[[tests]]\nname="reject"\nkind="compile-fail"\ntarget="negative"\n'
                    'expected-diagnostic="vix_negative_marker"\n'
                    '[[tests]]\nname="run"\ntarget="app"\n')
                manifest.write_text(ordinary + tests)
                (root / "main.cpp").write_text('int main(){return 0;}\n')
                negative = root / "negative.cpp"
                negative.write_text('static_assert(false,"vix_negative_marker");\n')

                def command(*arguments, expected=0):
                    result = subprocess.run([VIX, *arguments], cwd=root, env=env,
                        capture_output=True, text=True, timeout=60)
                    self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                    return result.stdout + result.stderr

                command("build", "-r")
                self.assertFalse(log.exists(), "ordinary build ran a negative compiler check")
                self.assertIn("reject", command("test", "--list"))
                for count in (1, 2):
                    output = command("test", "-r", "--diagnostics=off")
                    self.assertIn("2 passed, 0 failed", output)
                    self.assertIn("expected compiler rejection", output)
                    self.assertEqual(len(log.read_text().splitlines()), count)
                warm = command("build", "-r")
                self.assertIn("Up to date", warm)
                self.assertNotIn("Compiling ", warm)
                self.assertFalse(any(path.name.startswith("negative") for path in (root / ".vix/build").rglob("*.o")))
                negative.write_text('int main(){return 0;}\n')
                accepted = command("test", "-r", "--diagnostics=off", expected=1)
                self.assertIn("compiler accepted", accepted)
                self.assertIn("1 passed, 1 failed", accepted)
                stopped = command("test", "-r", "--diagnostics=off", "--fail-fast", expected=1)
                self.assertIn("0 passed, 1 failed", stopped)

                negative.write_text('int main(){int n="vix_negative_marker";return n;}\n')
                mismatch = command("test", "-r", "--diagnostics=off", expected=1)
                self.assertIn("expected source diagnostic", mismatch)
                negative.write_text('static_assert(false,"vix_negative_marker");\n')
                for mode in ("hang", "signal"):
                    manifest.write_text(ordinary + tests.replace('expected-diagnostic="vix_negative_marker"',
                        'expected-diagnostic="vix_negative_marker"\ntimeout-ms=200\nenvironment={VIX_CHECK_MODE=' + json.dumps(mode) + '}'))
                    failed = command("test", "-r", "--diagnostics=off", expected=1)
                    self.assertIn("reject ... FAILED", failed)
                    self.assertNotIn("expected compiler rejection", failed)
                manifest.write_text(ordinary + tests)
                self.assertIn("2 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                env["VIX_NATIVE_ENGINE_PLANNER"] = "0"
                self.assertIn("format 2", command("test", "-r", expected=2))
                env.pop("VIX_NATIVE_ENGINE_PLANNER")
                member = root / "member"
                member.mkdir()
                manifest.replace(member / "vix.toml")
                (root / "main.cpp").replace(member / "main.cpp")
                negative.replace(member / "negative.cpp")
                manifest.write_text('format=2\n[project]\nname="workspace-checks"\n'
                    '[[workspace.members]]\nname="member"\npath="member"\n')
                listed = command("test", "--list")
                self.assertIn("member::reject", listed)
                self.assertIn("member::run", listed)
                self.assertIn("2 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                (member / "negative.cpp").write_text('int main(){return 0;}\n')
                failed = command("test", "-r", "--diagnostics=off", expected=1)
                self.assertIn("compiler accepted", failed)
                self.assertIn("1 passed, 1 failed", failed)

        self.assertGreater(tested, 0, "qualification requires GCC or Clang")


if __name__ == "__main__":
    unittest.main()
