"""Native test target admission and real WASI archive inspection, not WASI execution."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from QualificationTools import require_tool_inputs

parser = argparse.ArgumentParser()
parser.add_argument("--cli", required=True, type=Path)
parser.add_argument("--compiler", type=Path)
parser.add_argument("--archiver", type=Path)
parser.add_argument("group", choices=("Admission", "ForeignArchives"))
options, remaining = parser.parse_known_args()
CLI = options.cli.resolve(strict=True)
if options.group == "ForeignArchives":
    configured = require_tool_inputs([
        ("VIX_CLI_TEST_FOREIGN_CLANG", options.compiler),
        ("VIX_CLI_TEST_WASI_ARCHIVER", options.archiver)])
    COMPILER, ARCHIVER = (Path(value).absolute() for value in configured)
    if os.name == "nt":
        print("NOT RUN: this foreign-driver symlink fixture requires a POSIX host", file=sys.stderr)
        raise SystemExit(77)


class Fixture(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="native cross tests Ω ")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.project = self.root / "project with spaces"
        self.project.mkdir()
        self.environment = dict(os.environ, CC="/missing/compiler", CXX="/missing/compiler",
                                AR="/missing/archiver", PYTHONOPTIMIZE="0", NO_COLOR="1")
        for name in ("CXXFLAGS", "CFLAGS", "CPPFLAGS", "LDFLAGS", "CPATH", "C_INCLUDE_PATH",
                     "CPLUS_INCLUDE_PATH", "VIX_SDK_ROOT", "VIX_SELECTED_SDK_PREFIX", "VIX_NATIVE_ENGINE_PLANNER"):
            self.environment.pop(name, None)
        for name in ("HOME", "USERPROFILE", "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_CONFIG_HOME",
                     "XDG_DATA_HOME", "TMPDIR"):
            path = self.root / name
            path.mkdir()
            self.environment[name] = str(path)

    def manifest(self, text):
        empty = "targets=[]\n" if "[[targets]]" not in text else ""
        (self.project / "vix.toml").write_text('format=2\n' + empty + '[project]\nname="cross-test-fixture"\n' + text,
                                               encoding="utf-8")

    def invoke(self, *arguments, expected=0):
        result = subprocess.run([str(CLI), "test", *arguments], cwd=self.project, env=self.environment,
                                capture_output=True, text=True, timeout=90)
        output = result.stdout + result.stderr
        self.assertEqual(result.returncode, expected, output)
        return output


class Admission(Fixture):
    def test_argument_shapes_and_conflicts(self):
        self.manifest('[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                      '[[tests]]\nname="check"\ntarget="app"\n')
        (self.project / "main.cpp").write_text("#error admission must not compile this source\n")
        for arguments, reason in [
            (("-p",), "Missing value for --platform"),
            (("-p=",), "Missing value for --platform"),
            (("--platform=",), "Missing value for --platform"),
            (("--sysroot",), "Missing value for --sysroot"),
            (("--platform=native", "-p=wasm32-wasi"), "Conflicting test platform"),
            (("--sysroot=one", "--sysroot=two"), "Conflicting test sysroot"),
            (("--platform=native", "--ctest", "-N"), "Native toolchain options cannot"),
            (("--platform=unknown", "--list"), "known operating system and architecture"),
        ]:
            with self.subTest(arguments=arguments):
                self.assertIn(reason, self.invoke(*arguments, expected=2))
        self.assertIn("check", self.invoke("--platform=native", "-p=native", "--list"))
        self.assertFalse((self.project / ".vix/build").exists())

    def test_foreign_run_requires_declared_host_runner(self):
        self.manifest('[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                      '[[tests]]\nname="check"\ntarget="app"\n')
        (self.project / "main.cpp").write_text("#error foreign admission must precede compilation\n")
        output = self.invoke("-p", "wasm32-wasi", expected=2)
        self.assertIn("declared host runner", output)
        self.assertNotIn("compiler is unavailable", output)

    def test_host_only_commands_do_not_ignore_target_configuration(self):
        command = [sys.executable, "-c", "print('host-command-ready')"]
        self.manifest('[[tests]]\nname="host-only"\ncommand=' + json.dumps(command) + '\n')
        self.assertIn("target artifacts", self.invoke("--platform=wasm32-wasi", expected=2))
        sdk = self.root / "SDK with spaces Ω"
        sdk.mkdir()
        self.assertIn("target artifacts", self.invoke("--sysroot", str(sdk), "--diagnostics=off", expected=2))
        self.assertIn("1 passed, 0 failed", self.invoke("--platform=native", "--diagnostics=off"))

    def test_external_cmake_keeps_its_own_toolchain_authority(self):
        (self.project / "CMakeLists.txt").write_text('cmake_minimum_required(VERSION 3.23)\nproject(external NONE)\n')
        self.environment["PATH"] = ""
        output = self.invoke("--platform=native", "--list", expected=2)
        self.assertIn("external CMake retains", output)
        self.assertFalse((self.project / ".vix").exists())


class ForeignArchives(Fixture):
    def test_archive_target_scope_sysroot_and_warm_reuse(self):
        tools = self.root / "configured tools"
        tools.mkdir()
        cxx, cc = tools / "wasm32-wasi-clang++", tools / "wasm32-wasi-clang"
        cxx.symlink_to(COMPILER)
        cc.symlink_to(COMPILER)
        self.environment.update(CXX=str(cxx), CC=str(cc), AR=str(ARCHIVER))
        marker = self.root / "observed archive.json"
        script = ("from pathlib import Path;import json,sys;"
                  "p=Path(sys.argv[1]);data=p.read_bytes();"
                  "assert data.startswith(b'!<arch>\\n') and b'\\x00asm\\x01\\x00\\x00\\x00' in data;"
                  "Path(sys.argv[2]).write_text(json.dumps(dict(artifact=str(p))))")
        self.manifest('[[targets]]\nname="module"\nkind="static"\nsources=["module.cpp"]\n'
                      '[[tests]]\nname="inspect-archive"\ncommand=' + json.dumps([sys.executable, "-c", script]) + '\n'
                      'arguments=' + json.dumps([str(marker)]) + '\n'
                      'artifact-arguments=[{position=0,target="module"}]\n')
        (self.project / "module.cpp").write_text(
            '#if __has_include(<vix_cross_test_sdk.h>)\n'
            '#include <vix_cross_test_sdk.h>\n'
            '#else\n#define SDK_VALUE 41\n#endif\n'
            'int value(){return SDK_VALUE;}\n')
        first = self.invoke("--platform=wasm32-wasi", "--fail-fast", "--verbose")
        self.assertIn("1 passed, 0 failed", first)
        artifact = Path(json.loads(marker.read_text())["artifact"])
        self.assertTrue(artifact.is_file())
        before = artifact.read_bytes()
        warm = self.invoke("-p=wasm32-wasi", "--fail-fast", "--verbose")
        self.assertNotIn("Compiling ", warm)
        self.assertNotIn("Linking ", warm)
        self.assertEqual(before, artifact.read_bytes())
        sdk = self.root / "explicit SDK Ω"
        headers = sdk / "include"
        headers.mkdir(parents=True)
        (headers / "vix_cross_test_sdk.h").write_text('#define SDK_VALUE 42\n')
        self.assertIn("1 passed, 0 failed", self.invoke("--platform=wasm32-wasi", "--sysroot", os.path.relpath(sdk, self.project),
                                                      "--fail-fast", "--verbose"))
        sdk_artifact = Path(json.loads(marker.read_text())["artifact"])
        self.assertNotEqual(artifact, sdk_artifact, "SDK selections must have distinct build contexts")
        self.assertNotEqual(before, sdk_artifact.read_bytes(), "The selected SDK header must affect compilation")
        sdk_warm = self.invoke("--platform=wasm32-wasi", "--sysroot", str(sdk), "--fail-fast", "--verbose")
        self.assertNotIn("Compiling ", sdk_warm)
        self.assertNotIn("Linking ", sdk_warm)
        restored = self.invoke("--platform=wasm32-wasi", "--fail-fast", "--verbose")
        self.assertNotIn("Compiling ", restored)
        self.assertNotIn("Linking ", restored)
        self.assertEqual(artifact, Path(json.loads(marker.read_text())["artifact"]))
        self.assertEqual(before, artifact.read_bytes())
        self.assertIn("sysroot", self.invoke("--platform=wasm32-wasi", "--sysroot", str(sdk / "missing"),
                                            "--fail-fast", expected=2).lower())
        self.assertIn("must match", self.invoke("--platform=aarch64-unknown-linux-android21", "--fail-fast",
                                                "--verbose", expected=2))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0], options.group, *remaining])
