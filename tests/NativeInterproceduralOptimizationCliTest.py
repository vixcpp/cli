"""Native IPO binds real tools and preserves cached artifact publication."""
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
class NativeInterproceduralOptimization(unittest.TestCase):
    def test_archive_requirements_and_failed_link_recovery(self):
        compiler = shutil.which("g++")
        archiver = shutil.which("ar")
        self.assertIsNotNone(compiler, "this fixture requires the GCC LTO provider")
        self.assertIsNotNone(archiver)
        with tempfile.TemporaryDirectory(prefix="vix ipo cli ") as temporary:
            fixture = Path(temporary)
            root = fixture / "project"
            root.mkdir()
            log = fixture / "commands.jsonl"
            cxx = fixture / "compiler wrapper"
            ar = fixture / "archiver wrapper"
            cxx.write_text("#!" + sys.executable + "\n" +
                "import os,sys,json\n" +
                "with open(" + repr(str(log)) + ",'a') as out: out.write(json.dumps(['compiler',sys.argv[1:]])+'\\n')\n" +
                "if os.environ.get('VIX_IPO_FAIL_LINK')=='1' and '-o' in sys.argv and '-c' not in sys.argv and '-###' not in sys.argv:\n" +
                " print('injected IPO linkage failure',file=sys.stderr); sys.exit(17)\n" +
                "os.execv(" + repr(compiler) + ",[" + repr(compiler) + "]+sys.argv[1:])\n")
            ar.write_text("#!" + sys.executable + "\n" +
                "import os,sys,json\n" +
                "with open(" + repr(str(log)) + ",'a') as out: out.write(json.dumps(['archiver',sys.argv[1:]])+'\\n')\n" +
                "os.execv(" + repr(archiver) + ",[" + repr(archiver) + "]+sys.argv[1:])\n")
            cxx.chmod(0o700)
            ar.chmod(0o700)
            env = dict(os.environ, CXX=str(cxx), AR=str(ar), CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                HOME=str(fixture / "home"), XDG_CACHE_HOME=str(fixture / "cache"),
                VIX_SELECTED_SDK_PREFIX=str(fixture / "no-sdk"), NO_COLOR="1", DEBUGINFOD_URLS="")
            env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            env.pop("VIX_IPO_FAIL_LINK", None)
            manifest = root / "vix.toml"
            declaration = ('format=2\n[project]\nname="ipo-cli"\n'
                '[[targets]]\nname="core"\nkind="static"\ninterprocedural-optimization=true\nsources=["value.cpp"]\n'
                '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\nuses={private=["core"]}\n'
                '[[tests]]\nname="consumer"\ntarget="app"\n')
            manifest.write_text(declaration)
            source = root / "value.cpp"
            source.write_text('int value(){return 41;}\n')
            timestamp = source.stat().st_mtime_ns
            (root / "main.cpp").write_text('#include <cstdio>\nint value();int main(){std::printf("ipo%d\\n",value());}\n')

            def command(*arguments, expected=0):
                result = subprocess.run([VIX, *arguments], cwd=root, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                return result.stdout + result.stderr

            def counts():
                values = [json.loads(line) for line in log.read_text().splitlines()]
                compiled = sum(kind == "compiler" and "-c" in args and "-###" not in args for kind, args in values)
                linked = sum(kind == "compiler" and "-o" in args and "-c" not in args and "-###" not in args for kind, args in values)
                archived = sum(kind == "archiver" for kind, args in values)
                return compiled, linked, archived

            command("build", "-r")
            initial = counts()
            self.assertEqual(initial, (2, 1, 1))
            commands = [json.loads(line) for line in log.read_text().splitlines()]
            for kind, args in commands:
                if kind == "compiler" and "-c" in args and "-###" not in args:
                    self.assertEqual("-flto" in args, str(source) in args)
            for value in (41, 42, 41):
                source.write_text('int value(){return ' + str(value) + ';}\n')
                os.utime(source, ns=(timestamp, timestamp))
                built = command("build", "-r")
                if value == 41:
                    self.assertNotIn("Compiling ", built)
                self.assertIn("ipo" + str(value) + "\n", command("run", "app", "-r", "--diagnostics=off"))
                self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                before = counts()
                self.assertIn("Up to date", command("build", "-r"))
                self.assertEqual(counts(), before, "warm IPO build compiled, linked or archived")
            source.write_text('int value(){return 42;}\n')
            os.utime(source, ns=(timestamp, timestamp))
            command("build", "-r")
            binaries = list((root / ".vix/build").glob("*/backend/app"))
            self.assertEqual(len(binaries), 1, "build/run/test created incompatible IPO contexts")
            executable = binaries[0]
            self.assertEqual(subprocess.check_output([str(executable)], text=True), "ipo42\n")
            source.write_text('int value(){return 41;}\n')
            os.utime(source, ns=(timestamp, timestamp))
            before_failure = counts()
            env["VIX_IPO_FAIL_LINK"] = "1"
            failed = command("build", "-r", expected=17)
            self.assertIn("injected IPO linkage failure", failed)
            self.assertEqual(counts()[0], before_failure[0], "return to cached IPO source recompiled an object")
            self.assertEqual(subprocess.check_output([str(executable)], text=True), "ipo42\n")
            env.pop("VIX_IPO_FAIL_LINK")
            retried = command("build", "-r")
            self.assertIn("Linking ", retried)
            self.assertEqual(counts()[0], before_failure[0], "retry recompiled an already restored IPO object")
            self.assertEqual(subprocess.check_output([str(executable)], text=True), "ipo41\n")
            env["LDFLAGS"] = "-fno-lto"
            self.assertIn("explicit disable", command("build", "-r", expected=2))
            env["LDFLAGS"] = ""
            self.assertIn("Up to date", command("build", "-r"))
            manifest.write_text(declaration.replace('sources=["main.cpp"]', 'interprocedural-optimization=false\nsources=["main.cpp"]'))
            self.assertIn("explicit disable", command("build", "-r", expected=2))
            manifest.write_text(declaration)
            self.assertIn("ipo41\n", command("run", "app", "-r", "--diagnostics=off"))


if __name__ == "__main__":
    unittest.main()
