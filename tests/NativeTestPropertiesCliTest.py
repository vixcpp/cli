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
ARGUMENTS = ["with space", "", "$<CONFIG>;literal", "\nleading", 'quote"backslash\\]]']
VALUE = '\n; $<CONFIG> [[ ]] " \\'


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class NativeTestProperties(unittest.TestCase):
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
        self.assertGreater(tested, 0, "qualification requires GCC or Clang")


if __name__ == "__main__":
    unittest.main()
