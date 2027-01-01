"""Host-side test commands reuse native registration and Engine execution."""

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

if sys.version_info < (3, 11):
    raise SystemExit("Native command tests require Python 3.11 or newer")
if not __debug__:
    raise SystemExit("Native command fixture assertions must remain enabled")

VIX = str(Path(sys.argv.pop(1)).resolve(strict=True))
PYTHON = str(Path(sys.executable).resolve(strict=True))


class NativeTestCommands(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="vix host command Ω ")
        self.addCleanup(self.temporary.cleanup)
        self.scratch = Path(self.temporary.name)
        self.root = self.scratch / "project Ω"
        self.root.mkdir()
        self.environment = dict(os.environ, NO_COLOR="1", DEBUGINFOD_URLS="", PYTHONOPTIMIZE="0")
        for name in ("VIX_NATIVE_ENGINE_PLANNER", "VIX_ROOT", "VIX_HOME", "VIX_SDK_ROOT",
                     "CXXFLAGS", "CFLAGS", "CPPFLAGS", "LDFLAGS"):
            self.environment.pop(name, None)
        for variable, name in (("HOME", "home"), ("USERPROFILE", "home"),
                               ("XDG_CACHE_HOME", "cache"), ("XDG_STATE_HOME", "state"),
                               ("XDG_CONFIG_HOME", "config"), ("XDG_DATA_HOME", "data"),
                               ("TMPDIR", "tmp")):
            directory = self.scratch / name
            directory.mkdir(exist_ok=True)
            self.environment[variable] = str(directory)
        self.environment.update(PATH="", CC="/missing-unused-c-compiler", CXX="/missing-unused-cxx-compiler",
                                AR="/missing-unused-archiver", VIX_SELECTED_SDK_PREFIX=str(self.scratch / "absent-sdk"))

    def invoke(self, *arguments, expected=0):
        result = subprocess.run([VIX, *arguments], cwd=self.root, env=self.environment,
                                capture_output=True, text=True, timeout=90)
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, expected, output)
        return output

    def declaration(self, command, *, arguments=(), extra=""):
        return ('format=2\ntargets=[]\n[project]\nname="host-commands"\n'
                '[[tests]]\nname="check"\ncommand=' + json.dumps(command) +
                '\narguments=' + json.dumps(list(arguments)) + '\n' + extra)

    def test_command_without_compiler_retains_arguments_exit_and_timeout(self):
        script = self.root / "inspect command Ω.py"
        marker = self.root / "observed.json"
        script.write_text('import json,os,sys,time\nfrom pathlib import Path\n'
                          'Path(os.environ["MARKER"]).write_text(json.dumps(dict(argv=sys.argv[1:],'
                          'cwd=str(Path.cwd()),value=os.environ["VALUE"])))\n'
                          'if os.environ.get("WAIT"):time.sleep(20)\n'
                          'sys.exit(int(os.environ.get("EXIT","17")))\n', encoding="utf-8")
        arguments = ["", "spaces Ω ; $<CONFIG>", 'quote"slash\\', "\nnew line"]
        fields = dict(MARKER=str(marker), VALUE="literal ; $(no shell)", EXIT="17")
        environment = "environment=" + json.dumps(fields).replace(": ", " = ") + "\n"
        # JSON object keys use quotes, which are valid TOML quoted keys.
        text = self.declaration([PYTHON, "-B", str(script), "prefix"], arguments=arguments,
                                extra=environment + "expected-exit-code=17\ntimeout-ms=5000\nrun-serial=true\n")
        manifest = self.root / "vix.toml"
        manifest.write_text(text, encoding="utf-8")
        self.environment["LDFLAGS"] = "-Wl,@unused-opaque-input"
        self.assertIn("check", self.invoke("test", "--list"))
        for _ in range(2):
            output = self.invoke("test", "--diagnostics=off", "--fail-fast", "--verbose")
            self.assertIn("1 passed, 0 failed", output)
            self.assertNotIn("Compiling ", output)
            self.assertNotIn("Linking ", output)
            observed = json.loads(marker.read_text())
            self.assertEqual(observed["argv"], ["prefix", *arguments])
            self.assertEqual(observed["cwd"], str(self.root.resolve()))
            self.assertEqual(observed["value"], fields["VALUE"])
        manifest.write_text(text.replace("expected-exit-code=17", "expected-exit-code=18"), encoding="utf-8")
        self.assertIn("exit 17, expected 18", self.invoke("test", "--diagnostics=off", expected=1))
        timed = text.replace("timeout-ms=5000", "timeout-ms=300").replace(
            "expected-exit-code=17", "expected-exit-code=0").replace(
            '"EXIT" = "17"', '"EXIT" = "0", "WAIT" = "yes"')
        manifest.write_text(timed, encoding="utf-8")
        self.assertIn("time limit exceeded", self.invoke("test", "--diagnostics=off", expected=1))
        missing = self.declaration([str(self.root / "missing host tool")], extra="expected-exit-code=127\n")
        manifest.write_text(missing, encoding="utf-8")
        missing_output = self.invoke("test", "--diagnostics=off", expected=2)
        self.assertNotIn("1 passed", missing_output)
        self.assertIn("process startup failed", missing_output)
        manifest.write_text(text + 'target="app"\n', encoding="utf-8")
        self.assertIn("command", self.invoke("test", "--diagnostics=off", expected=2))

    def test_workspace_commands_keep_distinct_owner_directories(self):
        workspace = 'format=2\n[project]\nname="command-workspace"\n'
        for name in ("left", "right"):
            member = self.root / (name + " member Ω")
            member.mkdir()
            workspace += '[[workspace.members]]\nname=' + json.dumps(name) + '\npath=' + json.dumps(member.name) + '\n'
            (member / "check.py").write_text('from pathlib import Path\nPath("marker").write_text(str(Path.cwd()))\n', encoding="utf-8")
            (member / "vix.toml").write_text(self.declaration([PYTHON, "-B", "check.py"]), encoding="utf-8")
        (self.root / "vix.toml").write_text(workspace, encoding="utf-8")
        listed = self.invoke("test", "--list")
        self.assertIn("left::check", listed)
        self.assertIn("right::check", listed)
        self.assertIn("2 passed, 0 failed", self.invoke("test", "--diagnostics=off", "--fail-fast"))
        for name in ("left", "right"):
            member = self.root / (name + " member Ω")
            self.assertEqual((member / "marker").read_text(), str(member.resolve()))

    @unittest.skipUnless(sys.platform.startswith("linux"), "GCC/Clang artifact fixture runs on Linux")
    def test_command_builds_only_declared_artifact_arguments(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "targeted artifact qualification requires GCC or Clang")
        self.environment.update(PATH=os.pathsep.join(dict.fromkeys((str(Path(compiler).parent), "/usr/bin", "/bin"))),
                                CXX=compiler, CC=shutil.which("gcc") or shutil.which("clang"), AR=shutil.which("ar"))
        (self.root / "needed.cpp").write_text('int main(){return 0;}\n')
        (self.root / "unused.cpp").write_text('#error unrelated target must not be compiled\n')
        (self.root / "inspect.py").write_text('from pathlib import Path\nimport subprocess,sys\n'
            'assert len(sys.argv)==2 and Path(sys.argv[1]).is_file()\nsubprocess.run([sys.argv[1]],check=True)\n'
            '(Path(__file__).resolve().parent.parent/"bound-marker").write_text(Path(sys.argv[1]).name)\n')
        text = ('format=2\n[project]\nname="bound-command"\n'
                '[[targets]]\nname="needed"\nkind="executable"\ndefault-build=false\nsources=["needed.cpp"]\n'
                '[[targets]]\nname="unused"\nkind="executable"\nsources=["unused.cpp"]\n'
                '[[tests]]\nname="inspect"\ncommand=' + json.dumps([PYTHON, "-B", "inspect.py"]) +
                '\nartifact-arguments=[{position=0,target="needed"}]\ntimeout-ms=10000\n')
        (self.root / "vix.toml").write_text(text, encoding="utf-8")
        self.assertIn("1 passed, 0 failed", self.invoke("test", "--diagnostics=off", "--fail-fast", "--verbose"))
        self.assertTrue((self.scratch / "bound-marker").read_text().startswith("needed"))
        warm = self.invoke("test", "--diagnostics=off", "--fail-fast", "--verbose")
        self.assertIn("1 passed, 0 failed", warm)
        self.assertNotIn("Compiling ", warm)
        self.assertNotIn("Linking ", warm)


if __name__ == "__main__":
    unittest.main()
