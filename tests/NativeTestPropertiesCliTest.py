"""Registered native tests retain literal argv and child-only environment."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())
FIXTURE = Path(__file__).parent / "fixtures/native/TestArguments.cpp"
ARGUMENTS = ["with space", "", "$<CONFIG>;literal", "\nleading", 'quote"backslash\\]]', '${VIX_TEST_PROGRAM}', '\\${VIX_TEST_PROGRAM}']
VALUE = '\n; $<CONFIG> [[ ]] " \\ ${VIX_TEST_PROGRAM}'


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class NativeTestProperties(unittest.TestCase):
    def test_runner_wraps_the_real_target_and_preserves_execution_policy(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="vix-native-test-runner-") as temporary:
            base = Path(temporary)
            root, member = base / "workspace", base / "workspace/member"
            member.mkdir(parents=True)
            (root / "vix.toml").write_text('format=2\n[project]\nname="runner-workspace"\n'
                '[[workspace.members]]\nname="member"\npath="member"\n')
            shutil.copyfile(FIXTURE, member / "main.cpp")
            marker, runner_marker = base / "child-observed", base / "runner-observed"
            prefix = 'runner; $<CONFIG> "with space"'
            script = ('import os,sys,time,subprocess\nfrom pathlib import Path\n'
                'if sys.argv[1] != ' + repr(prefix) + ': sys.exit(91)\n'
                'if Path.cwd().resolve() != Path(__file__).parent.resolve(): sys.exit(92)\n'
                'Path(os.environ["RUNNER_OBSERVATION"]).write_text("runner reached\\n")\n'
                'print("RUNNER_REACHED",flush=True)\n'
                'if os.environ.get("VIX_RUNNER_WAIT") == "yes": time.sleep(30)\n'
                'sys.exit(subprocess.run(sys.argv[2:]).returncode)\n')
            (member / "runner.py").write_text(script)
            tools = base / "host-tools"
            tools.mkdir()
            (tools / "vix-fixture-python").symlink_to(sys.executable)
            environment = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                HOME=str(base / "home"), XDG_CACHE_HOME=str(base / "cache"),
                VIX_SELECTED_SDK_PREFIX=str(base / "no-sdk"), NO_COLOR="1", DEBUGINFOD_URLS="")
            environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            def registration(expected=17, actual=17, wait=False, missing=False, bare=False):
                program = "vix-fixture-python" if bare else sys.executable
                runner = [str(base / "does-not-exist")] if missing else [program, "runner.py", prefix]
                values = dict(VIX_TEST_VALUE=VALUE, VIX_TEST_EMPTY="", VIX_TEST_MARKER=str(marker),
                    VIX_TEST_EXIT=str(actual), RUNNER_OBSERVATION=str(runner_marker))
                if wait:
                    values["VIX_RUNNER_WAIT"] = "yes"
                if bare:
                    values["PATH"] = str(tools)
                fields = ','.join(name + '=' + json.dumps(value) for name, value in values.items())
                (member / "vix.toml").write_text('format=2\n[project]\nname="runner-member"\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                    '[[tests]]\nname="wrapped"\ntarget="app"\nrunner=' + json.dumps(runner) + '\narguments=' +
                    json.dumps(ARGUMENTS) + '\nenvironment={' + fields + '}\nexpected-exit-code=' + str(expected) +
                    '\ntimeout-ms=' + ('1000' if wait else '5000') + '\n')
            def command(*arguments, expected=0, env=None):
                result = subprocess.run([VIX, *arguments], cwd=root, env=env or environment,
                    capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                return result.stdout + result.stderr
            registration()
            self.assertIn("member::wrapped", command("test", "--list", env=dict(environment, CXX="/missing-unused-compiler")))
            for profile in ((), ("-r",)):
                for repetition in range(2):
                    marker.unlink(missing_ok=True)
                    runner_marker.unlink(missing_ok=True)
                    observed = command("test", *profile, "--diagnostics=off", "--verbose")
                    self.assertIn("1 passed, 0 failed", observed)
                    self.assertEqual(runner_marker.read_text(), "runner reached\n")
                    self.assertEqual(marker.read_text(), "observed all test arguments and environment\n")
                    if repetition:
                        self.assertNotIn("Compiling ", observed)
                        self.assertNotIn("Linking ", observed)
            registration(bare=True)
            selected_runner = command("test", "-r", "--diagnostics=off", "--verbose")
            self.assertIn("1 passed, 0 failed", selected_runner)
            self.assertNotIn("Compiling ", selected_runner)
            self.assertNotIn("Linking ", selected_runner)
            registration(expected=18)
            wrong = command("test", "-r", "--diagnostics=off", expected=1)
            self.assertIn("exit 17, expected 18", wrong)
            self.assertNotIn("Compiling ", wrong)
            registration(expected=0, wait=True)
            marker.unlink(missing_ok=True)
            runner_marker.unlink(missing_ok=True)
            expired = command("test", "-r", "--diagnostics=off", expected=1)
            self.assertIn("time limit exceeded", expired)
            self.assertEqual(runner_marker.read_text(), "runner reached\n")
            self.assertFalse(marker.exists())
            registration(expected=127, missing=True)
            runner_marker.unlink(missing_ok=True)
            missing = command("test", "-r", "--diagnostics=off", expected=2)
            self.assertIn("native test process observation was incomplete", missing)
            self.assertFalse(marker.exists())
            self.assertFalse(runner_marker.exists())
            registration()
            recovered = command("test", "-r", "--diagnostics=off", "--verbose")
            self.assertIn("1 passed, 0 failed", recovered)
            self.assertNotIn("Compiling ", recovered)
            self.assertNotIn("Linking ", recovered)
            refused = command("test", "-r", "--asan", expected=2, env=dict(environment, CXX="/missing-unused-compiler"))
            self.assertIn("runner instrumentation and report provenance", refused)
            marker.unlink(missing_ok=True)
            runner_marker.unlink(missing_ok=True)
            direct_env = dict(environment, VIX_TEST_VALUE=VALUE, VIX_TEST_EMPTY="", VIX_TEST_MARKER=str(marker),
                VIX_TEST_EXIT="17", RUNNER_OBSERVATION=str(runner_marker))
            command("run", "member::app", "-r", "--diagnostics=off", "--", *ARGUMENTS, expected=17, env=direct_env)
            self.assertFalse(runner_marker.exists(), "test runner was implicitly applied to vix run")
            self.assertEqual(marker.read_text(), "observed all test arguments and environment\n")
            self.assertIn("Up to date", command("build", "member::app", "-r"))

    def test_member_tests_receive_arguments_and_isolated_environment(self):
        tested = 0
        for compiler in (shutil.which("g++"), shutil.which("clang++")):
            if not compiler:
                continue
            tested += 1
            with self.subTest(compiler=compiler), tempfile.TemporaryDirectory(prefix="vix-test-properties-") as temporary:
                base = Path(temporary)
                root = base / "workspace"
                member = root / "member"
                member.mkdir(parents=True)
                shutil.copyfile(FIXTURE, member / "main.cpp")
                (root / "vix.toml").write_text('format=2\n[project]\nname="tests"\n'
                    '[[workspace.members]]\nname="member"\npath="member"\n')
                markers = [base / "first-observation", base / "second-observation"]
                text = 'format=2\n[project]\nname="member"\n[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                for name, marker in zip(("first", "second"), markers):
                    text += f'[[tests]]\nname="{name}"\ntarget="app"\narguments={json.dumps(ARGUMENTS)}\n'
                    text += 'environment={VIX_TEST_VALUE=' + json.dumps(VALUE) + ',VIX_TEST_EMPTY="",VIX_TEST_MARKER=' + json.dumps(str(marker)) + '}\n'
                (member / "vix.toml").write_text(text)
                environment = dict(os.environ, HOME=str(base / "home"), XDG_CACHE_HOME=str(base / "cache"),
                    CXX=compiler, NO_COLOR="1", VIX_SELECTED_SDK_PREFIX=str(base / "no-sdk"),
                    VIX_TEST_VALUE="parent value", VIX_TEST_EMPTY="parent nonempty", DEBUGINFOD_URLS="")
                environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)

                def command(*arguments, expected=0):
                    result = subprocess.run([VIX, *arguments], cwd=root, env=environment,
                                            capture_output=True, text=True, timeout=120)
                    self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                    return result.stdout + result.stderr

                listed = command("test", "--list")
                self.assertIn("member::first", listed)
                self.assertIn("member::second", listed)
                for profile in ((), ("-r",)):
                    for repetition in range(2):
                        for marker in markers:
                            marker.unlink(missing_ok=True)
                        observed = command("test", *profile, "--diagnostics=off", "--verbose")
                        if repetition:
                            self.assertNotIn("Compiling ", observed)
                            self.assertNotIn("Linking ", observed)
                        for marker in markers:
                            self.assertEqual(marker.read_text(), "observed all test arguments and environment\n")
                        self.assertIn("Up to date", command("build", "member::app", *profile))
                    self.assertEqual(environment["VIX_TEST_VALUE"], "parent value")
                    self.assertEqual(environment["VIX_TEST_EMPTY"], "parent nonempty")
                # Changing registration data must not recompile or relink the program.
                (member / "vix.toml").write_text(text.replace(json.dumps(VALUE), '"wrong child value"'))
                for marker in markers:
                    marker.unlink(missing_ok=True)
                command("test", "-r", "--diagnostics=off", expected=1)
                self.assertTrue(all(not marker.exists() for marker in markers))
                self.assertIn("Up to date", command("build", "member::app", "-r"))
                expected_text = text.replace('environment={',
                    'expected-exit-code=17\ntimeout-ms=0\nenvironment={VIX_TEST_EXIT="17",')
                (member / "vix.toml").write_text(expected_text)
                accepted = command("test", "-r", "--diagnostics=off", "--fail-fast")
                self.assertEqual(accepted.count("expected exit 17"), 2, accepted)
                self.assertIn("2 passed, 0 failed", accepted)
                instrumented = command("test", "-r", "--asan")
                self.assertEqual(instrumented.count("expected exit 17"), 2, instrumented)
                (member / "vix.toml").write_text(expected_text.replace('expected-exit-code=17', 'expected-exit-code=18'))
                rejected = command("test", "-r", "--diagnostics=off", expected=1)
                self.assertEqual(rejected.count("exit 17, expected 18"), 2, rejected)
                timed_text = expected_text.replace('timeout-ms=0', 'timeout-ms=300').replace(
                    'expected-exit-code=17', 'expected-exit-code=0').replace(
                    'environment={', 'environment={VIX_TEST_MODE="wait-success",')
                (member / "vix.toml").write_text(timed_text)
                for marker in markers:
                    marker.unlink(missing_ok=True)
                expired = command("test", "-r", "--diagnostics=off", expected=1)
                self.assertEqual(expired.count("time limit exceeded"), 2, expired)
                self.assertEqual(expired.count("validated inputs before waiting"), 2, expired)
                self.assertTrue(all(not marker.exists() for marker in markers))
                self.assertIn("Up to date", command("build", "member::app", "-r"))
                (member / "vix.toml").write_text(expected_text)
                recovered = command("test", "-r", "--diagnostics=off", "--fail-fast")
                self.assertEqual(recovered.count("expected exit 17"), 2, recovered)
                self.assertTrue(all(marker.exists() for marker in markers))
                for field, replacement in (("timeout-ms", "-1"), ("expected-exit-code", "256")):
                    invalid = expected_text.replace(field + ("=0" if field == "timeout-ms" else "=17"), field + "=" + replacement)
                    (member / "vix.toml").write_text(invalid)
                    failed = command("test", "-r", "--diagnostics=off", expected=2)
                    self.assertIn("tests[0]." + field, failed)
        self.assertGreater(tested, 0, "qualification requires GCC or Clang")

    def test_test_expectation_does_not_change_run_exit_status(self):
        with tempfile.TemporaryDirectory(prefix="vix-test-run-status-") as temporary:
            root = Path(temporary) / "project"
            root.mkdir()
            (root / "main.cpp").write_text("int main(){return 17;}\n")
            (root / "vix.toml").write_text('format=2\n[project]\nname="status"\n[[targets]]\n'
                'name="app"\nkind="executable"\nsources=["main.cpp"]\n[[tests]]\n'
                'name="expected"\ntarget="app"\nexpected-exit-code=17\n')
            compiler = shutil.which("g++") or shutil.which("clang++")
            self.assertIsNotNone(compiler, "qualification requires GCC or Clang")
            environment = dict(os.environ, HOME=str(Path(temporary) / "home"),
                XDG_CACHE_HOME=str(Path(temporary) / "cache"), CXX=compiler,
                VIX_SELECTED_SDK_PREFIX=str(Path(temporary) / "no-sdk"), NO_COLOR="1", DEBUGINFOD_URLS="")
            environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            for arguments, expected in ((["test", "-r", "--diagnostics=off"], 0),
                                        (["run", "app", "-r", "--diagnostics=off"], 17)):
                result = subprocess.run([VIX, *arguments], cwd=root, env=environment,
                                        capture_output=True, text=True, timeout=90)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
