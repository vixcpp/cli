"""Toolchain system requirements propagate without an SDK or package provider."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class NativeSystemRequirements(unittest.TestCase):
    def test_math_link_requirement_from_a_workspace_interface(self):
        compiler = shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="vix-math-system-") as temporary:
            root = Path(temporary)
            (root / "api").mkdir()
            (root / "app").mkdir()
            (root / "vix.toml").write_text('format=2\n[project]\nname="math-workspace"\n'
                '[[workspace.members]]\nname="api"\npath="api"\n'
                '[[workspace.members]]\nname="app"\npath="app"\n')
            api = 'format=2\n[project]\nname="math-api"\n[[targets]]\nname="math"\nkind="interface"\nsystem={interface=["math"]}\n'
            (root / "api/vix.toml").write_text(api)
            (root / "app/vix.toml").write_text('format=2\n[project]\nname="math-consumer"\n'
                '[[targets]]\nname="app"\nkind="executable"\nsources=["main.c"]\n'
                '[[targets.local-uses]]\nmember="api"\ntarget="math"\nvisibility="private"\n'
                '[[tests]]\nname="math-consumer"\ntarget="app"\n')
            (root / "app/main.c").write_text('#include <math.h>\n#include <stdio.h>\nvolatile double input=0.5;\n'
                'int main(void){double x=sin(input);puts(x>0.47&&x<0.49?"math=41":"wrong");return x>0.47&&x<0.49?0:1;}\n')
            environment = dict(os.environ, HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                CC=compiler, CXX=str(root / "missing-unused-cxx"), CFLAGS="", CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), NO_COLOR="1", DEBUGINFOD_URLS="")
            environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)

            def command(*arguments, expected=0):
                result = subprocess.run([VIX, *arguments], cwd=root, env=environment,
                    capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                return result.stdout + result.stderr

            command("build", "-r", "--verbose")
            self.assertIn("math=41", command("run", "app::app", "-r", "--diagnostics=off"))
            self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
            self.assertIn("Up to date", command("build", "-r"))
            (root / "api/vix.toml").write_text(api.replace('system={interface=["math"]}', ''))
            failed = command("build", "-r", "--verbose", expected=1)
            self.assertNotIn("Compiling ", failed)
            self.assertIn("sin", failed)
            self.assertIn("undefined", failed)
            (root / "api/vix.toml").write_text(api)
            self.assertIn("Up to date", command("build", "-r"))
            self.assertIn("math=41", command("run", "app::app", "-r", "--diagnostics=off"))

    def test_thread_requirement_propagates_across_workspace_members(self):
        tested = 0
        for compiler in (shutil.which("g++"), shutil.which("clang++")):
            if not compiler:
                continue
            tested += 1
            with self.subTest(compiler=compiler), tempfile.TemporaryDirectory(prefix="vix-system-requirements-") as temporary:
                base = Path(temporary)
                root = base / "project"
                for member in ("api", "library", "app"):
                    (root / member).mkdir(parents=True)
                (root / "vix.toml").write_text('format=2\n[project]\nname="thread-workspace"\n'
                    '[[workspace.members]]\nname="api"\npath="api"\n'
                    '[[workspace.members]]\nname="library"\npath="library"\n'
                    '[[workspace.members]]\nname="app"\npath="app"\n'
                    '[[targets]]\nname="plain"\nkind="executable"\nsources=["plain.cpp"]\n')
                (root / "plain.cpp").write_text('#ifdef _REENTRANT\n#error unrelated thread requirement leaked\n#endif\nint main(){return 0;}\n')
                api = 'format=2\n[project]\nname="api"\n[[targets]]\nname="threads"\nkind="interface"\nsystem={interface=["threads"]}\n'
                (root / "api/vix.toml").write_text(api)
                (root / "library/vix.toml").write_text('format=2\n[project]\nname="library"\n'
                    '[[targets]]\nname="worker"\nkind="static"\nsources=["worker.cpp"]\n'
                    '[[targets.local-uses]]\nmember="api"\ntarget="threads"\nvisibility="public"\n')
                (root / "library/worker.cpp").write_text('#include <thread>\n#ifndef _REENTRANT\n#error thread compilation requirement missing\n#endif\n'
                    'int answer(){int value=0;std::thread worker([&]{value=41;});worker.join();return value;}\n')
                (root / "app/vix.toml").write_text('format=2\n[project]\nname="app"\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                    '[[targets.local-uses]]\nmember="library"\ntarget="worker"\nvisibility="private"\n'
                    '[[tests]]\nname="thread-test"\ntarget="app"\n')
                (root / "app/main.cpp").write_text('#include <iostream>\n#ifndef _REENTRANT\n#error public thread requirement missing\n#endif\n'
                    'int answer();int main(){const int value=answer();std::cout<<"thread answer="<<value<<"\\n";return value==41?0:1;}\n')
                environment = dict(os.environ, HOME=str(base / "home"), XDG_CACHE_HOME=str(base / "cache"),
                    CXX=compiler, VIX_SELECTED_SDK_PREFIX=str(base / "no-sdk"), NO_COLOR="1", DEBUGINFOD_URLS="")
                environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)

                def command(*arguments, expected=0):
                    result = subprocess.run([VIX, *arguments], cwd=root, env=environment,
                        capture_output=True, text=True, timeout=120)
                    self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                    return result.stdout + result.stderr

                for profile in ((), ("-r",)):
                    command("build", *profile, "--verbose")
                    self.assertIn("thread answer=41", command("run", "app::app", *profile, "--diagnostics=off"))
                    for _ in range(2):
                        observed = command("test", *profile, "--diagnostics=off", "--verbose")
                        self.assertIn("1 passed, 0 failed", observed)
                        self.assertNotIn("Compiling ", observed)
                        self.assertNotIn("Linking ", observed)
                        self.assertNotIn("Archiving ", observed)
                        self.assertIn("Up to date", command("build", *profile))
                for repetition in range(2):
                    instrumented = command("test", "-r", "--san", "--verbose")
                    self.assertIn("1 passed, 0 failed", instrumented)
                    if repetition:
                        self.assertNotIn("Compiling ", instrumented)
                        self.assertNotIn("Linking ", instrumented)
                (root / "api/vix.toml").write_text(api.replace('["threads"]', '["not-supported"]'))
                refused = command("build", "-r", expected=2)
                self.assertIn("targets[0].system.interface[0]", refused)
                self.assertIn("unsupported system requirement", refused)
                (root / "api/vix.toml").write_text(api)
                self.assertIn("Up to date", command("build", "-r"))
        self.assertGreater(tested, 0, "qualification requires GCC or Clang")


if __name__ == "__main__":
    unittest.main()
