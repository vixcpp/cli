"""Feature selection uses the shared native graph and preserves cache validity."""
import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native execution currently supports Linux")
class NativeFeatures(unittest.TestCase):
    def test_dev_tracks_reactivation_and_repair_of_a_conditional_member(self):
        compiler = shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="vix-optional-member-dev-") as temporary:
            root = Path(temporary)
            env = dict(os.environ, CC=compiler, CXX=str(root / "missing-unused-cxx"),
                CFLAGS="", CXXFLAGS="", CPPFLAGS="", LDFLAGS="", HOME=str(root / "home"),
                XDG_CACHE_HOME=str(root / "cache"), VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"),
                NO_COLOR="1", DEBUGINFOD_URLS="")
            env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            (root / "optional").mkdir()
            member = root / "optional/vix.toml"
            member.write_text('invalid = [\n')
            (root / "main.c").write_text('#include <stdio.h>\n#include <unistd.h>\n'
                '#ifndef VALUE\n#define VALUE 0\n#endif\n'
                'int main(void){printf("MEMBER_VALUE=%d\\n",VALUE);fflush(stdout);for(;;)sleep(1);}\n')
            def selection(enabled):
                (root / "vix.toml").write_text('format=2\n[project]\nname="optional-member-dev"\nfeatures=' +
                    ('["extra"]\n' if enabled else '[]\n') + '[[features]]\nname="extra"\n'
                    '[[workspace.members]]\nname="optional"\npath="optional"\nrequires-features=["extra"]\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.c"]\n'
                    '[[targets.local-uses]]\nmember="optional"\ntarget="api"\nvisibility="private"\nrequires-features=["extra"]\n')
            selection(False)
            stdout, stderr = root / "dev.out", root / "dev.err"
            with stdout.open("w") as out, stderr.open("w") as err:
                child = subprocess.Popen([VIX, "dev", "app", "--diagnostics=off"], cwd=root, env=env, stdout=out, stderr=err)
                def observe(text, count=1):
                    deadline = time.monotonic() + 15
                    while time.monotonic() < deadline:
                        output = stdout.read_text() + stderr.read_text()
                        self.assertIsNone(child.poll(), output)
                        if output.count(text) >= count:
                            return
                        time.sleep(0.025)
                    self.fail("conditional member dev did not reach expected state: " + output)
                try:
                    observe("MEMBER_VALUE=0\n")
                    selection(True)
                    observe(str(member))
                    member.write_text('format=2\n[project]\nname="optional"\n'
                        '[[targets]]\nname="api"\nkind="interface"\ndefinitions={interface=["VALUE=41"]}\n')
                    observe("MEMBER_VALUE=41\n")
                    selection(False)
                    observe("MEMBER_VALUE=0\n", count=2)
                    child.send_signal(signal.SIGINT)
                    self.assertEqual(child.wait(timeout=5), 0)
                finally:
                    if child.poll() is None:
                        child.terminate()
                        child.wait(timeout=5)

    def test_conditional_workspace_member_is_not_loaded_when_disabled(self):
        compiler = shutil.which("gcc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="vix-optional-member-cli-") as temporary:
            root = Path(temporary)
            env = dict(os.environ, CC=compiler, CXX=str(root / "missing-unused-cxx"),
                CFLAGS="", CXXFLAGS="", CPPFLAGS="", LDFLAGS="", HOME=str(root / "home"),
                XDG_CACHE_HOME=str(root / "cache"), VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"),
                NO_COLOR="1", DEBUGINFOD_URLS="")
            env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            (root / "main.c").write_text('#include <stdio.h>\n#ifndef VALUE\n#define VALUE 0\n#endif\nint main(void){printf("%d\\n",VALUE);}\n')
            def selection(enabled):
                (root / "vix.toml").write_text('format=2\n[project]\nname="optional-workspace"\nfeatures=' +
                    ('["extra"]\n' if enabled else '[]\n') + '[[features]]\nname="extra"\n'
                    '[[workspace.members]]\nname="optional"\npath="optional"\nrequires-features=["extra"]\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.c"]\n'
                    '[[targets.local-uses]]\nmember="optional"\ntarget="api"\nvisibility="private"\nrequires-features=["extra"]\n'
                    '[[tests]]\nname="consumer"\ntarget="app"\n')
            def command(*arguments, expected=0):
                result = subprocess.run([VIX, *arguments], cwd=root, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                return result.stdout + result.stderr
            selection(False)
            command("build", "-r")
            self.assertIn("0\n", command("run", "app", "-r", "--diagnostics=off"))
            selection(True)
            self.assertIn("member directory is unavailable", command("build", "-r", expected=2))
            (root / "optional").mkdir()
            (root / "optional/vix.toml").write_text('invalid = [\n')
            selection(False)
            command("build", "-r")
            selection(True)
            self.assertIn("vix.toml", command("build", "-r", expected=2))
            (root / "optional/vix.toml").write_text('format=2\n[project]\nname="optional"\n'
                '[[targets]]\nname="api"\nkind="interface"\ndefinitions={interface=["VALUE=41"]}\n')
            for index, enabled in enumerate((False, True, False, True)):
                selection(enabled)
                built = command("build", "-r", "--verbose")
                if index >= 2:
                    self.assertNotIn("Compiling ", built)
                    self.assertIn("Linking ", built)
                self.assertIn(("41" if enabled else "0") + "\n", command("run", "app", "-r", "--diagnostics=off"))
                self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                self.assertIn("Up to date", command("build", "-r"))

    def test_workspace_member_feature_selection(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="vix-member-features-cli-") as temporary:
            root = Path(temporary)
            env = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
            env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            member = root / "member"
            member.mkdir()
            member_manifest = ('format=2\n[project]\nname="member-options"\nfeatures=["slow"]\n'
                '[[features]]\nname="slow"\n[[features]]\nname="fast"\nconflicts=["slow"]\n'
                '[[targets]]\nname="slow-config"\nkind="interface"\nrequires-features=["slow"]\ndefinitions={interface=["VALUE=42"]}\n'
                '[[targets]]\nname="fast-config"\nkind="interface"\nrequires-features=["fast"]\ndefinitions={interface=["VALUE=41"]}\n'
                '[[targets]]\nname="config"\nkind="interface"\n'
                '[[targets.feature-uses]]\ntarget="slow-config"\nvisibility="interface"\nrequires-features=["slow"]\n'
                '[[targets.feature-uses]]\ntarget="fast-config"\nvisibility="interface"\nrequires-features=["fast"]\n'
                '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\nuses={private=["config"]}\n'
                '[[tests]]\nname="consumer"\ntarget="app"\n')
            (member / "vix.toml").write_text(member_manifest)
            (member / "main.cpp").write_text('#include <cstdio>\n#ifndef VALUE\n#define VALUE 0\n#endif\nint main(){std::printf("%d\\n",VALUE);}\n')
            def selection(field):
                (root / "vix.toml").write_text('format=2\n[project]\nname="workspace-options"\nfeatures=["root-only"]\n'
                    '[[features]]\nname="root-only"\n[[workspace.members]]\nname="member"\npath="member"\n' + field)
            def command(*arguments, cwd=root, expected=0):
                result = subprocess.run([VIX, *arguments], cwd=cwd, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
                return result.stdout + result.stderr
            for index, (field, value) in enumerate((("", 42), ('features=["fast"]\n', 41), ('features=[]\n', 0), ('features=["fast"]\n', 41))):
                selection(field)
                build = command("build", "-r", "--verbose")
                if index == 3:
                    self.assertNotIn("Compiling ", build)
                    self.assertIn("Linking ", build)
                self.assertIn(str(value) + "\n", command("run", "member::app", "-r", "--diagnostics=off"))
                self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                self.assertIn("Up to date", command("build", "-r"))
                self.assertEqual((member / "vix.toml").read_text(), member_manifest)
            selection('features=["unknown"]\n')
            error = command("build", "-r", expected=2)
            self.assertIn("workspace.members.member.features", error)
            self.assertIn("unknown native feature", error)
            self.assertIn("42\n", command("run", "app", "-r", "--diagnostics=off", cwd=member))
            self.assertEqual((member / "vix.toml").read_text(), member_manifest)

    def test_conditional_local_edge(self):
        compiler = shutil.which("g++") or shutil.which("clang++")
        self.assertIsNotNone(compiler)
        with tempfile.TemporaryDirectory(prefix="vix-conditional-local-cli-") as temporary:
            root = Path(temporary)
            env = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
            env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            member = root / "member"
            member.mkdir()
            (member / "vix.toml").write_text('format=2\n[project]\nname="member"\n'
                '[[targets]]\nname="optional"\nkind="static"\ndefault-build=false\nsources=["optional.cpp"]\n'
                'definitions={public=["HAS_LOCAL"]}\n')
            (member / "optional.cpp").write_text('int local_value(){return 41;}\n')
            (root / "main.cpp").write_text('#include <cstdio>\n#ifdef HAS_LOCAL\n'
                'int local_value();int main(){std::printf("%d\\n",local_value());}\n'
                '#else\nint main(){std::puts("0");}\n#endif\n')
            def command(*arguments):
                result = subprocess.run([VIX, *arguments], cwd=root, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                return result.stdout + result.stderr
            for index, enabled in enumerate((False, True, False, True)):
                (root / "vix.toml").write_text('format=2\n[project]\nname="local"\nfeatures=' +
                    ('["local"]' if enabled else '[]') + '\n[[features]]\nname="local"\n'
                    '[[workspace.members]]\nname="member"\npath="member"\n'
                    '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                    '[[targets.local-uses]]\nmember="member"\ntarget="optional"\nvisibility="private"\nrequires-features=["local"]\n'
                    '[[tests]]\nname="consumer"\ntarget="app"\n')
                build = command("build", "-r", "--verbose")
                if index >= 2:
                    self.assertNotIn("Compiling ", build)
                    self.assertIn("Linking ", build)
                self.assertIn(("41" if enabled else "0") + "\n", command("run", "app", "-r", "--diagnostics=off"))
                self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                self.assertIn("Up to date", command("build", "-r"))

    def test_features_linkage_tests_and_workspace(self):
        tested = 0
        for compiler in (shutil.which("g++"), shutil.which("clang++")):
            if not compiler:
                continue
            tested += 1
            with self.subTest(compiler=compiler), tempfile.TemporaryDirectory(prefix="vix-native-feature-cli-") as temporary:
                root = Path(temporary)
                env = dict(os.environ, CXX=compiler, CXXFLAGS="", CPPFLAGS="", LDFLAGS="",
                    HOME=str(root / "home"), XDG_CACHE_HOME=str(root / "cache"),
                    VIX_SELECTED_SDK_PREFIX=str(root / "no-sdk"), DEBUGINFOD_URLS="", NO_COLOR="1")
                env.pop("VIX_NATIVE_ENGINE_PLANNER", None)
                def manifest(selection):
                    return ('format=2\n[project]\nname="feature-cli"\nfeatures=[' + selection + ']\n'
                        '[[features]]\nname="base"\n'
                        '[[features]]\nname="extra"\nrequires=["base"]\nconflicts=["tiny"]\n'
                        '[[features]]\nname="tiny"\n'
                        '[[targets]]\nname="optional"\nkind="static"\nrequires-features=["extra"]\n'
                        'sources=["optional.cpp"]\ndefinitions={public=["HAS_EXTRA"]}\n'
                        '[[targets]]\nname="unavailable"\nkind="executable"\nrequires-features=["tiny"]\n'
                        'sources=["unavailable.cpp"]\n'
                        '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
                        '[[targets.feature-uses]]\ntarget="optional"\nvisibility="private"\nrequires-features=["extra"]\n'
                        '[[tests]]\nname="consumer"\ntarget="app"\n'
                        '[[tests]]\nname="disabled-consumer"\ntarget="unavailable"\n')
                (root / "main.cpp").write_text('#include <cstdio>\n#ifdef HAS_EXTRA\n'
                    'int optional_value();int main(){std::printf("%d\\n",optional_value());}\n'
                    '#else\nint main(){std::puts("0");}\n#endif\n')
                source_manifest = root / "vix.toml"
                def command(*arguments, status=0):
                    result = subprocess.run([VIX, *arguments], cwd=root, env=env, capture_output=True,
                        text=True, timeout=60)
                    self.assertEqual(result.returncode, status, result.stdout + result.stderr)
                    return result.stdout + result.stderr
                source_manifest.write_text(manifest(""))
                self.assertIn("0\n", command("run", "app", "-r", "--diagnostics=off"))
                (root / "optional.cpp").write_text('int optional_value(){return 41;}\n')
                command("build", "-r")  # Record the same include namespace for both feature states.
                for index, selection in enumerate(('"extra"', '', '"extra"')):
                    source_manifest.write_text(manifest(selection))
                    build = command("build", "-r", "--verbose")
                    if index > 0:
                        self.assertNotIn("Compiling ", build)
                        self.assertIn("Linking ", build)
                    self.assertIn(("41" if selection else "0") + "\n", command("run", "app", "-r", "--diagnostics=off"))
                    listing = command("test", "--list", "-r")
                    self.assertIn("consumer", listing)
                    self.assertNotIn("disabled-consumer", listing)
                    self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                    self.assertIn("Up to date", command("build", "-r"))
                source_manifest.write_text(manifest('"extra","tiny"'))
                self.assertIn("conflict", command("build", "-r", status=2))
                source_manifest.write_text(manifest(""))
                self.assertIn("missing", command("build", "optional", "-r", status=2))
                member = root / "member"
                member.mkdir()
                for name in ("vix.toml", "main.cpp", "optional.cpp"):
                    (root / name).replace(member / name)
                source_manifest.write_text('format=2\n[project]\nname="workspace"\nfeatures=["extra"]\n'
                    '[[features]]\nname="extra"\n[[workspace.members]]\nname="member"\npath="member"\n')
                self.assertIn("0\n", command("run", "member::app", "-r", "--diagnostics=off"))
                self.assertIn("1 passed, 0 failed", command("test", "-r", "--diagnostics=off"))
                self.assertIn("Up to date", command("build", "-r"))
        self.assertGreater(tested, 0, "qualification requires GCC or Clang")


if __name__ == "__main__":
    unittest.main()
