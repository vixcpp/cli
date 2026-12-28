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
    def test_positive_compilation_and_owned_outputs(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "qualification requires a native C++ compiler")
        with tempfile.TemporaryDirectory(prefix="vix-positive-cli-") as temporary:
            fixture = Path(temporary)
            root = fixture / "project"
            root.mkdir()
            log = fixture / "compiler.log"
            wrapper = fixture / "compiler"
            wrapper.write_text("#!" + sys.executable + "\n" +
                "import os,sys,json\n" +
                "if '-c' in sys.argv:\n" +
                " with open(" + repr(str(log)) + ",'a') as stream: stream.write(json.dumps(sys.argv[1:])+'\\n')\n" +
                " if os.environ.get('VIX_FAKE_COMPILE_PASS')=='1': sys.exit(0)\n" +
                "os.execv(" + repr(compiler) + ", [" + repr(compiler) + "]+sys.argv[1:])\n")
            wrapper.chmod(0o700)
            env = dict(os.environ, CXX=str(wrapper), CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
            env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            manifest = root / "vix.toml"
            declaration = ('format=2\n[project]\nname="positive-tests"\n'
                '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                '[[targets]]\nname="headers"\nkind="static"\ndefault-build=false\n'
                'sources=["positive.cpp"]\ncompile={private={exceptions=false,rtti=false}}\n'
                '[[tests]]\nname="accept"\nkind="compile-pass"\ntarget="headers"\n')
            runnable = '[[tests]]\nname="run"\ntarget="app"\n'
            manifest.write_text(declaration + runnable)
            (root / "main.cpp").write_text('int main(){return 0;}\n')
            positive = root / "positive.cpp"
            valid = ('#if defined(__EXCEPTIONS) || defined(__GXX_RTTI)\n#error wrong_compile_context\n#endif\n'
                '#warning vix_positive_warning\nstatic_assert(41==41,"vix_positive_marker");\n')
            positive.write_text(valid)

            def command(*arguments, expected=0, environment=None):
                result = subprocess.run([VIX, *arguments], cwd=root, env=environment or env,
                    capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                return result.stdout + result.stderr

            command("build", "-r")
            ordinary_count = len(log.read_text().splitlines())
            listing_env = dict(env, CXX="missing-compiler-for-listing")
            self.assertIn("accept", command("test", "--list", environment=listing_env))
            self.assertEqual(len(log.read_text().splitlines()), ordinary_count)
            for count in (1, 2):
                output = command("test", "-r", "--diagnostics=off")
                self.assertIn("expected compiler acceptance", output)
                self.assertIn("2 passed, 0 failed", output)
                self.assertEqual(len(log.read_text().splitlines()), ordinary_count + count)
                checked = json.loads(log.read_text().splitlines()[-1])
                self.assertIn("-c", checked)
                self.assertNotIn("-fsyntax-only", checked)
                self.assertFalse(Path(checked[checked.index("-o") + 1]).exists())
                self.assertFalse(Path(checked[checked.index("-MF") + 1]).exists())
            warm = command("build", "-r")
            self.assertIn("Up to date", warm)
            self.assertNotIn("Compiling ", warm)
            self.assertNotIn("Linking ", warm)
            self.assertNotIn("Archiving ", warm)
            self.assertFalse(any("headers" in path.name for path in (root / ".vix/build").rglob("*.a")))
            timestamp = positive.stat().st_mtime_ns
            positive.write_text(valid.replace("41==41", "42==41"))
            os.utime(positive, ns=(timestamp, timestamp))
            failed = command("test", "-r", "--diagnostics=off", expected=1)
            self.assertIn("accept ... FAILED", failed)
            self.assertIn("vix_positive_marker", failed)
            self.assertIn("1 passed, 1 failed", failed)
            stopped = command("test", "-r", "--diagnostics=off", "--fail-fast", expected=1)
            self.assertIn("0 passed, 1 failed", stopped)
            positive.write_text(valid)
            manifest.write_text(declaration + 'environment={VIX_FAKE_COMPILE_PASS="1"}\n' + runnable)
            absent = command("test", "-r", "--diagnostics=off", expected=1)
            self.assertIn("publishable artifact", absent)
            self.assertNotIn("expected compiler acceptance", absent)
            manifest.write_text(declaration + runnable)
            self.assertIn("2 passed, 0 failed", command("test", "--diagnostics=off"))
            member = root / "member"
            member.mkdir()
            for name in ("vix.toml", "positive.cpp", "main.cpp"):
                (root / name).replace(member / name)
            manifest.write_text('format=2\n[project]\nname="positive-workspace"\n'
                '[[workspace.members]]\nname="member"\npath="member"\n')
            output = command("test", "-r", "--diagnostics=off")
            self.assertIn("member::accept ... ok (expected compiler acceptance)", output)
            self.assertIn("2 passed, 0 failed", output)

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
