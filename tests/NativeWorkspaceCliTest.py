"""Native workspace commands share resolved targets and publication evidence."""
import hashlib
import os
from pathlib import Path
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class NativeWorkspaceCommands(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="vix-workspace-cli-")
        self.addCleanup(self.temporary.cleanup)
        self.base = Path(self.temporary.name)
        self.root = self.base / "project"
        for name in ("headers/include", "core/private", "app", "other"):
            (self.root / name).mkdir(parents=True)
        self.log = self.base / "work.log"
        self.invocations = self.base / "invocations.log"
        (self.base / "home").mkdir()
        self.barrier = self.base / "pause-compiler"
        self.ready = self.base / "compiler-ready"
        self.release = self.base / "release-compiler"
        self.environment = dict(os.environ, HOME=str(self.base / "home"),
                                XDG_CACHE_HOME=str(self.base / "cache"), NO_COLOR="1",
                                VIX_SELECTED_SDK_PREFIX=str(self.base / "no-sdk"))
        self.environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)
        for variable, name in (("CXX", "g++"), ("CC", "gcc"), ("AR", "ar")):
            real = shutil.which(name)
            self.assertIsNotNone(real, f"qualification requires {name}")
            wrapper = self.base / ("selected-" + variable.lower())
            if variable == "AR":
                body = f"printf 'archive\\n' >> {shlex.quote(str(self.log))}\n"
            else:
                body = (f"for arg do\n  if [ \"$arg\" = '-###' ]; then exec {shlex.quote(real)} \"$@\"; fi\ndone\n"
                        "mode=query\nfor arg do\n"
                        "  if [ \"$arg\" = -o ] && [ \"$mode\" != compile ]; then mode=link; fi\n"
                        "  if [ \"$arg\" = -c ]; then mode=compile; fi\ndone\n"
                        f"if [ \"$mode\" != query ]; then printf '%s\\n' \"$mode\" >> {shlex.quote(str(self.log))}; fi\n"
                        f"if [ \"$mode\" = compile ] && [ -f {shlex.quote(str(self.barrier))} ]; then\n"
                        f"  printf ready > {shlex.quote(str(self.ready))}\n"
                        f"  while [ ! -f {shlex.quote(str(self.release))} ]; do sleep 0.01; done\nfi\n")
            wrapper.write_text("#!/bin/sh\n" + f"printf 'called\\n' >> {shlex.quote(str(self.invocations))}\n" + body + f"exec {shlex.quote(real)} \"$@\"\n")
            wrapper.chmod(0o755)
            self.environment[variable] = str(wrapper)
        (self.root / "vix.toml").write_text('''format=2
[project]
name="workspace"
cxx-standard="c++23"
c-standard="c99"
[[workspace.members]]
name="headers"
path="headers"
[[workspace.members]]
name="core"
path="core"
[[workspace.members]]
name="app"
path="app"
[[workspace.members]]
name="other"
path="other"
''')
        (self.root / "headers/vix.toml").write_text('''format=2
[project]
name="headers"
[[targets]]
name="headers"
kind="interface"
includes={interface=["include"]}
''')
        (self.root / "core/vix.toml").write_text('''format=2
[project]
name="core"
[[targets]]
name="core"
kind="static"
sources=["core.cpp","base.c"]
includes={private=["private"]}
[[targets.local-uses]]
member="headers"
target="headers"
visibility="public"
''')
        (self.root / "app/vix.toml").write_text('''format=2
[project]
name="app"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[targets.local-uses]]
member="core"
target="core"
visibility="private"
[[tests]]
name="checks"
target="app"
''')
        (self.root / "other/vix.toml").write_text('''format=2
[project]
name="other"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
[[tests]]
name="checks"
target="app"
''')
        self.header = self.root / "headers/include/value.hpp"
        self.header.write_text("inline constexpr int value=41;\n")
        (self.root / "core/private/private.hpp").write_text("#pragma once\n")
        (self.root / "core/core.cpp").write_text('''static_assert(__cplusplus==202002L);
#include <value.hpp>
#include <private.hpp>
extern "C" int base(void); int answer(){return value+base();}
''')
        (self.root / "core/base.c").write_text('_Static_assert(__STDC_VERSION__==201710L,"member C17"); int base(void){return 0;}\n')
        (self.root / "app/main.cpp").write_text('''#include <fstream>
#include <iostream>
#include <string>
#include <value.hpp>
#if __has_include(<private.hpp>)
#error private include leaked
#endif
int answer(); int main(int argc,char** argv){
if(argc>1 && std::string(argv[1])=="--path"){std::cout<<"PATH="<<argv[0]<<'\\n';return 0;}
if(argc==1){std::string text;std::ifstream("fixture.txt")>>text;if(text!="member")return 7;}
std::cout<<"VALUE="<<answer()<<'\\n';return 0;}
''')
        (self.root / "app/fixture.txt").write_text("member\n")
        (self.root / "other/main.cpp").write_text('''#include <iostream>
int main(){std::cout<<"OTHER=99\\n";return 0;}
''')

    def command(self, *arguments, expected=0, environment=None):
        result = subprocess.run([VIX, *arguments], cwd=self.root,
                                env=environment or self.environment, capture_output=True,
                                text=True, timeout=120)
        if expected == 0:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def program(self, *arguments):
        return self.command("run", "app::app", "-r", "--diagnostics=off", "--", *arguments)

    def test_wrapper_distinguishes_driver_queries_from_compilation(self):
        source = self.base / "query.cpp"
        source.write_text("int main(){return 0;}\n")
        object_file = self.base / "query.o"
        arguments = [self.environment["CXX"], "-c", str(source), "-o", str(object_file)]
        subprocess.run([arguments[0], "-###", *arguments[1:]], check=True,
            env=self.environment, capture_output=True, timeout=30)
        self.assertFalse(object_file.exists())
        self.assertFalse(self.log.exists(), "driver inspection was counted as compilation")
        subprocess.run(arguments, check=True, env=self.environment, capture_output=True, timeout=30)
        self.assertTrue(object_file.is_file())
        self.assertEqual(self.log.read_text(), "compile\n")
        executable = self.base / "query-app"
        subprocess.run([arguments[0], "-###", str(object_file), "-o", str(executable)],
            check=True, env=self.environment, capture_output=True, timeout=30)
        self.assertFalse(executable.exists())
        self.assertEqual(self.log.read_text(), "compile\n", "driver inspection was counted as linkage")

    def test_build_run_test_share_the_resolved_workspace(self):
        listed = self.command("test", "--list", "--diagnostics=off",
                              environment=dict(self.environment, CXX="/missing-unused-compiler"))
        self.assertIn("app::checks", listed.stdout)
        self.assertIn("other::checks", listed.stdout)
        self.assertFalse(self.invocations.exists(), "test listing executed a compiler or archiver")
        self.command("build", "-r", "-j", "2")
        before = self.log.read_bytes()
        self.assertIn("VALUE=41", self.program("run-mode").stdout)
        tested = self.command("test", "-r", "--diagnostics=off")
        self.assertNotIn("No tests", tested.stdout + tested.stderr)
        self.assertEqual(self.log.read_bytes(), before, "registered tests were planned separately or rebuilt compatible artifacts")
        self.command("test", "-r", "--diagnostics=off")
        self.command("build", "-r")
        self.assertEqual(self.log.read_bytes(), before)
        timestamp = self.header.stat().st_mtime_ns
        for value in (42, 41, 42, 41):
            self.header.write_text(f"inline constexpr int value={value};\n")
            os.utime(self.header, ns=(timestamp, timestamp))
            self.command("build", "app::app", "-r", "-j", "2")
            self.assertIn(f"VALUE={value}", self.program("run-mode").stdout)
        unchanged = self.log.read_bytes()
        self.command("build", "app::app", "-r")
        self.assertEqual(self.log.read_bytes(), unchanged)

    def test_member_manifest_change_cannot_publish_old_configuration(self):
        self.command("build", "app::app", "-r", "-j", "2")
        path_output = self.program("--path").stdout
        artifact = Path(next(line[5:] for line in path_output.splitlines() if line.startswith("PATH=")))
        old = hashlib.sha256(artifact.read_bytes()).hexdigest()
        self.header.write_text("inline constexpr int value=42;\n")
        self.barrier.touch()
        process = subprocess.Popen([VIX, "build", "app::app", "-r", "-j", "2"],
                                   cwd=self.root, env=self.environment, stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE, start_new_session=True)
        try:
            deadline = time.monotonic() + 15
            while not self.ready.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.01)
            self.assertTrue(self.ready.exists(), "compilation did not reach its barrier")
            manifest = self.root / "core/vix.toml"
            manifest.write_text(manifest.read_text().replace(
                'sources=["core.cpp","base.c"]', 'sources=["core.cpp","base.c"]\ndefinitions={private=["CONFIG_CHANGED=1"]}'))
            self.release.touch()
            stdout, stderr = process.communicate(timeout=90)
            self.assertNotEqual(process.returncode, 0, (stdout, stderr))
            self.assertIn(b"native configuration input changed during build", stderr)
        finally:
            self.release.touch()
            if process.poll() is None:
                process.terminate()
                try:
                    process.communicate(timeout=10)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.communicate(timeout=5)
        self.barrier.unlink()
        self.assertEqual(hashlib.sha256(artifact.read_bytes()).hexdigest(), old)
        observed = subprocess.run([str(artifact), "run-mode"], capture_output=True, text=True, timeout=10)
        self.assertEqual(observed.returncode, 0, observed.stderr)
        self.assertIn("VALUE=41", observed.stdout)
        self.assertFalse(list((self.root / ".vix/build").glob("**/*.vix-tmp-*")))
        self.command("build", "app::app", "-r", "-j", "2")
        self.assertIn("VALUE=42", self.program("run-mode").stdout)

    def test_member_alias_replacement_cannot_publish_another_source_tree(self):
        alias = self.root / "core"
        first_root, second_root = self.root / "core-a", self.root / "core-b"
        alias.rename(first_root)
        shutil.copytree(first_root, second_root)
        alias.symlink_to(first_root, target_is_directory=True)
        original = (first_root / "core.cpp").read_text()
        (second_root / "core.cpp").write_text(original.replace("value+base()", "value+base()+2"))
        self.assertEqual((first_root / "vix.toml").read_bytes(), (second_root / "vix.toml").read_bytes())
        self.command("build", "app::app", "-r", "-j", "2")
        self.assertIn("VALUE=41", self.program("run-mode").stdout)
        path_output = self.program("--path").stdout
        artifact = Path(next(line[5:] for line in path_output.splitlines() if line.startswith("PATH=")))
        previous = hashlib.sha256(artifact.read_bytes()).hexdigest()
        (first_root / "core.cpp").write_text(original.replace("value+base()", "value+base()+1"))
        self.barrier.touch()
        process = subprocess.Popen([VIX, "build", "app::app", "-r", "-j", "2"],
            cwd=self.root, env=self.environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE, start_new_session=True)
        try:
            deadline = time.monotonic() + 15
            while not self.ready.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.01)
            self.assertTrue(self.ready.exists(), "real compilation did not reach its barrier")
            alias.unlink()
            alias.symlink_to(second_root, target_is_directory=True)
            self.release.touch()
            stdout, stderr = process.communicate(timeout=60)
            if process.returncode == 0:
                stale = subprocess.run([str(artifact), "run-mode"], capture_output=True, text=True, timeout=10)
                self.fail("alias replacement was accepted: current member requires VALUE=43, executable reported " + stale.stdout)
            self.assertIn(b"native configuration source root changed during build", stderr)
        finally:
            self.release.touch()
            if process.poll() is None:
                process.terminate()
                try:
                    process.communicate(timeout=10)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.communicate(timeout=5)
        self.barrier.unlink()
        self.assertEqual(hashlib.sha256(artifact.read_bytes()).hexdigest(), previous)
        self.assertFalse(list((self.root / ".vix/build").glob("**/*.vix-tmp-*")))
        self.command("build", "app::app", "-r", "-j", "2")
        self.assertIn("VALUE=43", self.program("run-mode").stdout)
        (first_root / "core.cpp").write_text(original)
        alias.unlink()
        alias.symlink_to(first_root, target_is_directory=True)
        before = self.log.read_text()
        restored = self.command("build", "app::app", "-r", "--verbose")
        # Dependency files currently describe the other physical source tree;
        # only the two core units may need their source-specific requalification.
        self.assertNotIn("Compiling app", restored.stdout + restored.stderr)
        self.assertLessEqual(self.log.read_text()[len(before):].count("compile\n"), 2)
        self.assertIn("VALUE=41", self.program("run-mode").stdout)
        work = self.log.read_bytes()
        self.command("build", "app::app", "-r")
        self.assertEqual(self.log.read_bytes(), work)

    def test_invalid_member_reference_reports_the_actual_member(self):
        path = self.root / "app/vix.toml"
        path.write_text(path.read_text().replace('member="core"', 'member="missing"'))
        rejected = self.command("build", "-r", expected=1)
        self.assertIn("unknown workspace target: missing::core", rejected.stdout + rejected.stderr)
        self.assertIn("local-uses", rejected.stdout + rejected.stderr)
        self.assertIn("app/vix.toml", (rejected.stdout + rejected.stderr).replace("\\", "/"))
        self.assertFalse(self.invocations.exists())


if __name__ == "__main__":
    unittest.main()
