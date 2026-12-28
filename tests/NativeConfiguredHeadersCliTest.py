"""Configured headers are explicit native inputs, including workspace members."""
import hashlib
import json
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
class ConfiguredHeaders(unittest.TestCase):
    def test_verified_git_package_keeps_generated_sources_outside_materialization(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "qualification requires a native C++ compiler")
        self.assertIsNotNone(shutil.which("git"), "qualification requires Git for the local pinned package")
        with tempfile.TemporaryDirectory(prefix="vix-generated-package-cli-") as temporary:
            fixture = Path(temporary)
            root = fixture / "consumer"
            package = fixture / "upstream"
            root.mkdir()
            (package / "include").mkdir(parents=True)
            env = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                HOME=str(fixture / "home"), XDG_CACHE_HOME=str(fixture / "cache"),
                VIX_SELECTED_SDK_PREFIX=str(fixture / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1",
                GIT_CONFIG_NOSYSTEM="1", GIT_TERMINAL_PROMPT="0", GIT_AUTHOR_NAME="Vix test fixture",
                GIT_AUTHOR_EMAIL="fixture@example.invalid", GIT_COMMITTER_NAME="Vix test fixture",
                GIT_COMMITTER_EMAIL="fixture@example.invalid")
            env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            (package / "vix.package.toml").write_text('format=1\n[package]\nsource="git"\n'
                '[integration]\ntype="native-vix"\ninclude-roots=["include"]\n'
                '[[exports]]\nname="core"\nproject-target="core"\n')
            (package / "vix.toml").write_text('format=2\n[project]\nname="configured-package"\n'
                '[[targets]]\nname="core"\nkind="static"\nincludes={public=["include"]}\n'
                '[[targets.configured-sources]]\ninput="value.recipe"\noutput="nested/value.cpp"\nvalues={VALUE="41"}\n')
            (package / "include/value.hpp").write_text('#pragma once\nint value();\n')
            (package / "value.recipe").write_text('#include <value.hpp>\nint value(){return @VALUE@;}\n')

            def git(*arguments):
                return subprocess.check_output(["git", "-C", str(package), *arguments], env=env, stderr=subprocess.PIPE, text=True).strip()

            git("init", "-q")
            git("add", ".")
            git("commit", "-qm", "Add pinned generated-source fixture")
            revision = git("rev-parse", "HEAD")
            (root / "main.cpp").write_text('#include <value.hpp>\n#include <cstdio>\nint main(){std::printf("package%d\\n",value());}\n')
            (root / "vix.toml").write_text('format=2\n[project]\nname="consumer"\n'
                '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                '[[targets.package-uses]]\npackage="dep"\ntarget="core"\nvisibility="private"\n'
                '[[tests]]\nname="consumer"\ntarget="app"\n'
                '[[packages]]\nalias="dep"\nsource="git"\nrepository=' + json.dumps(package.as_uri()) +
                '\nrevision={commit="' + revision + '"}\n')

            def command(*arguments):
                result = subprocess.run([VIX, *arguments], cwd=root, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                return result.stdout + result.stderr

            command("add", package.as_uri(), "--commit", revision)
            command("install")
            lock = (root / "vix.lock").read_bytes()
            self.assertIn(revision.encode(), lock)
            materializations = [path.parent for path in (root / ".vix").rglob("vix.package.toml")]
            self.assertTrue(materializations, "test did not observe a materialized locked package")

            def snapshot(directory):
                return {str(path.relative_to(directory)): hashlib.sha256(path.read_bytes()).hexdigest()
                    for path in directory.rglob("*") if path.is_file()}

            content = {path: snapshot(path) for path in materializations}
            self.assertIn("package41\n", command("run", "app", "-r", "--diagnostics=off"))
            self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
            warm = command("build", "-r")
            self.assertIn("Up to date", warm)
            self.assertNotIn("Compiling ", warm)
            self.assertNotIn("Linking ", warm)
            self.assertNotIn("Archiving ", warm)
            for path in materializations:
                self.assertEqual(snapshot(path), content[path], "native generation modified locked package content")
            self.assertEqual((root / "vix.lock").read_bytes(), lock)
            package.rename(fixture / "unavailable-upstream")
            self.assertIn("offline", command("install", "--offline").lower())
            self.assertIn("package41\n", command("run", "app", "-r", "--diagnostics=off"))
            self.assertEqual((root / "vix.lock").read_bytes(), lock)

    def test_generated_translation_units_and_dev_watch(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler, "qualification requires a native C++ compiler")
        with tempfile.TemporaryDirectory(prefix="vix-configured-source-cli-") as temporary:
            fixture = Path(temporary)
            root = fixture / "project"
            root.mkdir()
            env = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                HOME=str(fixture / "home"), XDG_CACHE_HOME=str(fixture / "cache"),
                VIX_SELECTED_SDK_PREFIX=str(fixture / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
            env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            manifest = root / "vix.toml"
            declaration = ('format=2\n[project]\nname="configured-source-cli"\n'
                '[[targets]]\nname="core"\nkind="static"\n'
                '[[targets.configured-sources]]\ninput="value.recipe"\noutput="nested/value.cpp"\nvalues={VALUE="41"}\n'
                '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                'uses={private=["core"]}\n[[tests]]\nname="consumer"\ntarget="app"\n')
            manifest.write_text(declaration)
            template = root / "value.recipe"
            original = 'int value(){return @VALUE@;}\n'
            template.write_text(original)
            (root / "main.cpp").write_text('#include <cstdio>\nint value();int main(){std::printf("generated%d\\n",value());}\n')

            def command(*arguments, expected=0):
                result = subprocess.run([VIX, *arguments], cwd=root, env=env,
                    capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                return result.stdout + result.stderr

            for step, value in enumerate((41, 42, 41)):
                manifest.write_text(declaration.replace('VALUE="41"', 'VALUE="' + str(value) + '"'))
                built = command("build", "-r", "--verbose")
                if step == 2:
                    self.assertNotIn("Compiling ", built)
                    self.assertIn("Linking ", built)
                self.assertIn("generated" + str(value) + "\n", command("run", "app", "-r", "--diagnostics=off"))
                self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
            generated = next((root / ".vix/build").rglob("value.cpp"))
            modified = generated.stat().st_mtime_ns
            self.assertIn("Up to date", command("build", "-r"))
            self.assertEqual(generated.stat().st_mtime_ns, modified)
            self.assertFalse((root / "nested").exists(), "generated sources contaminated the source tree")
            self.assertEqual(template.read_text(), original)
            executable = next((root / ".vix/build").glob("*/backend/app"))
            digest = hashlib.sha256(executable.read_bytes()).hexdigest()
            template.write_text('@UNKNOWN_VALUE@\n')
            self.assertIn("undeclared value", command("build", "-r", expected=2))
            self.assertEqual(hashlib.sha256(executable.read_bytes()).hexdigest(), digest)
            template.write_text(original)
            self.assertIn("generated41\n", command("run", "app", "-r", "--diagnostics=off"))
            stdout = fixture / "dev.stdout"
            stderr = fixture / "dev.stderr"
            with stdout.open("w") as out, stderr.open("w") as err:
                child = subprocess.Popen([VIX, "dev", "app", "--diagnostics=off"], cwd=root, env=env, stdout=out, stderr=err)
                try:
                    def await_output(text):
                        deadline = time.monotonic() + 30
                        while time.monotonic() < deadline:
                            self.assertIsNone(child.poll(), stdout.read_text() + stderr.read_text())
                            if text in stdout.read_text():
                                return
                            time.sleep(0.025)
                        self.fail("native dev did not observe the declared source template: " + stdout.read_text() + stderr.read_text())
                    await_output("generated41")
                    template.write_text('int value(){return 42;}\n')
                    await_output("generated42")
                    child.send_signal(signal.SIGINT)
                    self.assertEqual(child.wait(timeout=15), 0, stdout.read_text() + stderr.read_text())
                finally:
                    if child.poll() is None:
                        child.kill()
                        child.wait()
            template.write_text(original)
            member = root / "member"
            member.mkdir()
            for name in ("vix.toml", "value.recipe", "main.cpp"):
                (root / name).replace(member / name)
            manifest.write_text('format=2\n[project]\nname="source-workspace"\n'
                '[[workspace.members]]\nname="member"\npath="member"\n')
            self.assertIn("generated41\n", command("run", "member::app", "-r", "--diagnostics=off"))
            self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
            self.assertIn("Up to date", command("build", "-r"))
            self.assertEqual((member / "value.recipe").read_text(), original)

    def test_sources_cache_and_workspace(self):
        tested = 0
        for compiler in (shutil.which("g++"), shutil.which("clang++")):
            if not compiler:
                continue
            tested += 1
            with self.subTest(compiler=compiler), tempfile.TemporaryDirectory(prefix="vix-configured-cli-") as temporary:
                root = Path(temporary)
                env = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                    HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                    VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
                env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
                manifest = root / "vix.toml"
                base = ('format=2\n[project]\nname="configured-cli"\n'
                    '[[targets]]\nname="config"\nkind="interface"\n'
                    '[[targets.configured-headers]]\ninput="config.in"\noutput="public/value.hpp"\n'
                    'visibility="interface"\nvalues={VALUE="41"}\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                    'uses={private=["config"]}\n[[tests]]\nname="consumer"\ntarget="app"\n')
                manifest.write_text(base)
                template = root / "config.in"
                original = '#pragma once\ninline constexpr int value=@VALUE@;\n'
                template.write_text(original)
                (root / "main.cpp").write_text('#include <public/value.hpp>\n#include <cstdio>\nint main(){std::printf("%d\\n",value);}\n')

                def command(*arguments, expected=0):
                    result = subprocess.run([VIX, *arguments], cwd=root, env=env,
                        capture_output=True, text=True, timeout=60)
                    self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                    return result.stdout + result.stderr

                configured = command("build", "config", "-r")
                self.assertNotIn("Up to date", configured, "fresh interface configuration was reported as no work")
                self.assertIn("Up to date", command("build", "config", "-r"))
                for step, value in enumerate((41, 42, 41)):
                    manifest.write_text(base.replace('VALUE="41"', 'VALUE="' + str(value) + '"'))
                    built = command("build", "-r", "--verbose")
                    if step == 2:
                        self.assertNotIn("Compiling ", built)
                        self.assertIn("Linking ", built)
                    self.assertIn(str(value) + "\n", command("run", "app", "-r", "--diagnostics=off"))
                    self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                    executable = next((root / ".vix/build").glob("*/backend/app"))
                    header = next(executable.parent.rglob("value.hpp"))
                    previous = header.stat().st_mtime_ns
                    warm = command("build", "-r")
                    self.assertIn("Up to date", warm)
                    self.assertEqual(header.stat().st_mtime_ns, previous)
                binary = next((root / ".vix/build").glob("*/backend/app"))
                digest = hashlib.sha256(binary.read_bytes()).hexdigest()
                template.write_text('@UNDECLARED@\n')
                self.assertIn("undeclared value", command("build", "-r", expected=2))
                self.assertEqual(hashlib.sha256(binary.read_bytes()).hexdigest(), digest)
                template.write_text(original)
                self.assertIn("41\n", command("run", "app", "-r", "--diagnostics=off"))
                member = root / "member"
                member.mkdir()
                for name in ("vix.toml", "main.cpp", "config.in"):
                    (root / name).replace(member / name)
                manifest.write_text('format=2\n[project]\nname="workspace-configuration"\n'
                    '[[workspace.members]]\nname="member"\npath="member"\n')
                self.assertIn("41\n", command("run", "member::app", "-r", "--diagnostics=off"))
                self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                self.assertIn("Up to date", command("build", "-r"))
                self.assertEqual((member / "config.in").read_text(), original)
                self.assertFalse((member / "public").exists(), "generated headers contaminated source directories")
        self.assertGreater(tested, 0, "qualification requires GCC or Clang")


if __name__ == "__main__":
    unittest.main()
