"""Linked native artifacts must describe the bytes used by their last publication."""

import hashlib
import os
from pathlib import Path
import shutil
import shlex
import signal
import subprocess
import sys
import tempfile
import time
import unittest


VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native Engine planner is Linux-only")
class NativeLinkedArtifactIdentity(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="vix-native-link-identity-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.project = self.root / "project"
        self.project.mkdir()
        home = self.root / "home"
        home.mkdir()
        self.environment = dict(os.environ, HOME=str(home),
                                XDG_CACHE_HOME=str(self.root / "cache"),
                                NO_COLOR="1", CCACHE_DISABLE="1")
        self.environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)

    def build(self, target="app", profile="-r", expected=0):
        arguments = [VIX, "build"]
        if target:
            arguments.append(target)
        if profile:
            arguments.append(profile)
        result = subprocess.run(arguments, cwd=self.project,
                                env=self.environment, capture_output=True,
                                text=True, timeout=90)
        if expected == 0:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def artifact(self, name):
        matches = list((self.project / ".vix" / "build").glob(f"*/backend/{name}"))
        self.assertEqual(len(matches), 1, matches)
        return matches[0]

    def test_compiler_probe_interruption_reaps_children(self):
        compiler = shutil.which("g++")
        self.assertIsNotNone(compiler)
        marker = self.root / "probe-pid"
        gate = self.root / "probe-release"
        enabled = self.root / "probe-enabled"
        enabled.touch()
        wrapper = self.root / "blocking-cxx-probe"
        wrapper.write_text("#!/bin/sh\nprobe=0\nfor arg do\n"
                           "  if [ \"$arg\" = -E ]; then probe=1; fi\ndone\n"
                           f"if [ \"$probe\" = 1 ] && [ -f {shlex.quote(str(enabled))} ]; then\n"
                           f"  printf '%s\\n' \"$$\" > {shlex.quote(str(marker))}\n"
                           f"  while [ ! -f {shlex.quote(str(gate))} ]; do sleep 0.05; done\nfi\n"
                           f"exec {shlex.quote(compiler)} \"$@\"\n")
        wrapper.chmod(0o755)
        self.environment["CXX"] = str(wrapper)
        (self.project / "vix.toml").write_text('''format=1
[project]
name="probe-interruption"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
''')
        (self.project / "main.cpp").write_text('#include <iostream>\nint main(){std::cout<<41;}\n')
        process = subprocess.Popen([VIX, "build", "app", "-r"], cwd=self.project,
                                   env=self.environment, stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE, start_new_session=True)
        probe_pid = None
        try:
            deadline = time.monotonic() + 15
            while not marker.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.01)
            self.assertTrue(marker.exists(), "the actual compiler probe did not reach its barrier")
            probe_pid = int(marker.read_text().strip())
            process.send_signal(signal.SIGINT)
            stdout, stderr = process.communicate(timeout=10)
            try:
                os.kill(probe_pid, 0)
                probe_alive = True
            except ProcessLookupError:
                probe_alive = False
            self.assertEqual(process.returncode, 130, (stdout, stderr, probe_alive))
            self.assertFalse(probe_alive, "compiler probe survived the cancelled operation")
        finally:
            gate.touch()
            for group in (process.pid, probe_pid):
                if group is None:
                    continue
                try:
                    os.killpg(group, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            process.communicate(timeout=5)
        enabled.unlink()
        self.build()
        self.assertEqual(self.output(), "41")

    def test_c_sources_use_the_selected_c_driver_and_restore_linked_inputs(self):
        compiler = shutil.which("gcc")
        self.assertIsNotNone(compiler, "native C qualification requires a C compiler")
        marker = self.root / "c-compilations"
        wrapper = self.root / "selected-cc"
        wrapper.write_text("#!/bin/sh\nfor arg do\n"
                           f"  if [ \"$arg\" = '-###' ]; then exec {shlex.quote(compiler)} \"$@\"; fi\ndone\nfor arg do\n"
                           f"  if [ \"$arg\" = -c ]; then printf 'compile\\n' >> {shlex.quote(str(marker))}; fi\n"
                           f"done\nexec {shlex.quote(compiler)} \"$@\"\n")
        wrapper.chmod(0o755)
        self.environment["CC"] = str(wrapper)
        (self.project / "vix.toml").write_text('''format=2
[project]
name="c-rollback"
c-standard="c11"
[[targets]]
name="base"
kind="static"
sources=["base.c"]
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
uses={private=["base"]}
''')
        header = self.project / "value.h"
        header.write_text("#define VALUE 41\n")
        (self.project / "base.c").write_text('#include "value.h"\n_Static_assert(__STDC_VERSION__ == 201112L, "C11 required");\nint value(void){return VALUE;}\n')
        (self.project / "main.cpp").write_text('#include <iostream>\nextern "C" int value(void); int main(){std::cout<<value();}\n')
        self.build()
        self.assertEqual(self.output(), "41")
        timestamp = header.stat().st_mtime_ns
        for value in (42, 41, 42, 41):
            header.write_text(f"#define VALUE {value}\n")
            os.utime(header, ns=(timestamp, timestamp))
            self.build()
            self.assertEqual(self.output(), str(value))
        compilations = marker.read_bytes()
        self.assertEqual(compilations.count(b"compile\n"), 2)
        artifact = self.artifact("app")
        unchanged = artifact.stat().st_mtime_ns
        warm = self.build()
        self.assertNotIn("Compiling ", warm.stdout + warm.stderr)
        self.assertNotIn("Linking ", warm.stdout + warm.stderr)
        self.assertEqual(marker.read_bytes(), compilations)
        self.assertEqual(artifact.stat().st_mtime_ns, unchanged)
        self.environment["CFLAGS"] = "-DVALUE=99"
        rejected = self.build(expected=1)
        self.assertIn("CFLAGS is not supported", rejected.stdout + rejected.stderr)
        self.assertEqual(self.output(), "41")
        self.assertEqual(artifact.stat().st_mtime_ns, unchanged)
        self.environment.pop("CFLAGS")

    def test_pure_c_does_not_require_an_unused_cxx_compiler(self):
        (self.project / "vix.toml").write_text('''format=2
[project]
name="pure-c"
c-standard="c17"
[[targets]]
name="app"
kind="executable"
sources=["main.c"]
''')
        (self.project / "main.c").write_text('#include <stdio.h>\nint main(void){puts("c-only");return 0;}\n')
        self.environment["CC"] = shutil.which("gcc")
        self.environment["CXX"] = str(self.root / "missing-unused-cxx")
        self.build()
        self.assertEqual(self.output(), "c-only")
        warm = self.build()
        self.assertNotIn("Compiling ", warm.stdout + warm.stderr)
        self.assertNotIn("Linking ", warm.stdout + warm.stderr)

    def test_format_two_requires_the_native_backend(self):
        (self.project / "vix.toml").write_text('''format=2
[project]
name="requires-native"
[[targets]]
name="app"
kind="executable"
sources=["main.cpp"]
''')
        (self.project / "main.cpp").write_text("int main(){return 0;}\n")
        self.environment["VIX_NATIVE_ENGINE_PLANNER"] = "0"
        rejected = self.build(expected=1)
        self.assertIn("format 2 requires the native Engine backend", rejected.stdout + rejected.stderr)
        self.assertFalse(list((self.project / ".vix").glob("**/app")))

    def output(self, name="app"):
        result = subprocess.run([str(self.artifact(name))], cwd=self.project,
                                capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        return result.stdout.strip()

    @staticmethod
    def digest(path):
        return hashlib.sha256(path.read_bytes()).hexdigest()

    @staticmethod
    def replace_preserving_time(path, before, after):
        original = path.stat()
        data = path.read_text()
        assert len(before) == len(after) and before in data
        path.write_text(data.replace(before, after))
        os.utime(path, ns=(original.st_atime_ns, original.st_mtime_ns))

    def write_executable(self):
        (self.project / "vix.toml").write_text(
            'format = 1\n[project]\nname = "identity"\n'
            '[[targets]]\nname = "app"\nkind = "executable"\n'
            'sources = ["main.cpp", "extra.cpp"]\n')
        (self.project / "main.cpp").write_text(
            '#include "value.hpp"\n#include <cstdio>\n'
            'int extra(); int main() { std::printf("%d\\n", value + extra()); }\n')
        (self.project / "extra.cpp").write_text('int extra() { return 1; }\n')
        (self.project / "value.hpp").write_text('inline constexpr int value = 41;\n')

    def test_interface_requirements_do_not_apply_to_their_owner(self):
        (self.project / "vix.toml").write_text(
            'format=1\n[project]\nname="interface-scope"\n'
            '[[targets]]\nname="iface"\nkind="interface"\ndefinitions={interface=["FROM_USE=1"]}\n'
            '[[targets]]\nname="dep"\nkind="shared"\nsources=["dep.cpp"]\n'
            'definitions={private=["OWN_PRIVATE=1"],public=["OWN_PUBLIC=1"],interface=["CONSUMER_ONLY=1"]}\n'
            'uses={interface=["iface"]}\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\nuses={private=["dep"]}\n')
        (self.project / "dep.cpp").write_text(
            '#if !defined(OWN_PRIVATE) || !defined(OWN_PUBLIC) || defined(CONSUMER_ONLY) || defined(FROM_USE)\n'
            '#error invalid owner scope\n#endif\nint value(){return 42;}\n')
        (self.project / "main.cpp").write_text(
            '#include <cstdio>\n#if defined(OWN_PRIVATE) || !defined(OWN_PUBLIC) || !defined(CONSUMER_ONLY) || !defined(FROM_USE)\n'
            '#error invalid consumer scope\n#endif\nint value(); int main(){std::printf("%d\\n",value());}\n')
        self.build()
        self.assertEqual(self.output(), "42")
        self.assertIn("Up to date", self.build().stdout)

    def exercise_relative_tool(self, archive=False):
        caller = self.project / "nested"
        caller.mkdir()
        if archive:
            (self.project / "vix.toml").write_text(
                'format=1\n[project]\nname="relative-archiver"\n'
                '[[targets]]\nname="base"\nkind="static"\nsources=["base.cpp"]\n')
            (self.project / "base.cpp").write_text('int base(){return 41;}\n')
            variable, fallback, target, argument = "AR", "ar", "base", "rcs"
        else:
            self.write_executable()
            variable, fallback, target, argument = "CXX", "c++", "app", "-c"
        selected = shutil.which(self.environment.get(variable, fallback))
        self.assertIsNotNone(selected)
        wrapper = self.root / "selected-tool"
        marker = self.root / "selected-tool-executed"
        wrapper.write_text('#!/bin/sh\nfor argument in "$@"; do\n'
            f'  if [ "$argument" = "-###" ]; then exec {shlex.quote(selected)} "$@"; fi\ndone\nfor argument in "$@"; do\n'
            f'  if [ "$argument" = {shlex.quote(argument)} ]; then\n'
            f'    printf selected > {shlex.quote(str(marker))}\n  fi\ndone\n'
            f'exec {shlex.quote(selected)} "$@"\n')
        wrapper.chmod(0o700)
        self.environment[variable] = os.path.relpath(wrapper, caller)
        result = subprocess.run([VIX, "build", target, "-r"], cwd=caller,
            env=self.environment, capture_output=True, text=True, timeout=90)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(marker.read_text(), "selected")
        if archive:
            self.assertTrue(self.artifact("libbase.a").is_file())
        else:
            self.assertEqual(self.output(), "42")
        warm = subprocess.run([VIX, "build", target, "-r"], cwd=caller,
            env=self.environment, capture_output=True, text=True, timeout=90)
        self.assertEqual(warm.returncode, 0, warm.stdout + warm.stderr)
        self.assertIn("Up to date", warm.stdout)

    def test_relative_compiler_selection_matches_execution(self):
        self.exercise_relative_tool()

    def test_relative_archiver_selection_matches_execution(self):
        self.exercise_relative_tool(archive=True)

    def exercise_configuration_edit(self, name, content):
        self.write_executable()
        compiler = shutil.which(self.environment.get("CXX", "c++"))
        self.assertIsNotNone(compiler)
        marker = self.root / "edit-configuration"
        wrapper = self.root / "compiler"
        destination = self.project / name
        wrapper.write_text(
            '#!/bin/sh\nfor argument in "$@"; do\n'
            f'  if [ "$argument" = "-###" ]; then exec {shlex.quote(compiler)} "$@"; fi\ndone\nfor argument in "$@"; do\n'
            '  if [ "$argument" = "-c" ]; then\n'
            f'    if [ -f {shlex.quote(str(marker))} ]; then\n'
            f'      printf %s {shlex.quote(content)} >> {shlex.quote(str(destination))}\n'
            f'      rm {shlex.quote(str(marker))}\n'
            '    fi\n    break\n  fi\ndone\n'
            f'exec {shlex.quote(compiler)} "$@"\n')
        wrapper.chmod(0o700)
        self.environment["CXX"] = str(wrapper)
        self.build()
        self.assertEqual(self.output(), "42")
        previous = self.digest(self.artifact("app"))
        self.replace_preserving_time(self.project / "value.hpp", "41", "42")
        marker.touch()
        rejected = self.build(expected=1)
        self.assertIn("configuration input changed during build", rejected.stdout + rejected.stderr)
        self.assertEqual(self.digest(self.artifact("app")), previous)
        self.assertEqual(self.output(), "42")
        if name == "vix.lock":
            destination.unlink()
        self.build()
        self.assertEqual(self.output(), "43")
        self.assertIn("Up to date", self.build().stdout)

    def test_manifest_changed_during_compilation_rejects_publication(self):
        self.exercise_configuration_edit("vix.toml", "\n# concurrent editor change\n")

    def test_lock_created_during_compilation_rejects_publication(self):
        self.exercise_configuration_edit("vix.lock", "incomplete lockfile")

    def test_executable_restores_headers_sources_and_publication_evidence(self):
        self.write_executable()
        header = self.project / "value.hpp"
        source = self.project / "extra.cpp"
        self.build()
        app = self.artifact("app")
        self.assertEqual(self.output(), "42")
        initial = self.digest(app)
        warm = self.build()
        self.assertIn("Up to date", warm.stdout)
        self.assertNotIn("Compiling", warm.stdout)
        self.assertNotIn("Linking", warm.stdout)

        for value, expected in (("42", "43"), ("41", "42"),
                                ("42", "43"), ("41", "42")):
            self.replace_preserving_time(header, "41" if value == "42" else "42", value)
            changed = self.build()
            self.assertIn("Linking app", changed.stdout)
            self.assertNotIn("Compiling extra.cpp", changed.stdout)
            self.assertEqual(self.output(), expected)
        self.assertEqual(self.digest(app), initial)

        self.replace_preserving_time(source, "return 1", "return 2")
        self.assertIn("Linking app", self.build().stdout)
        self.assertEqual(self.output(), "43")
        self.replace_preserving_time(source, "return 2", "return 1")
        restored = self.build()
        self.assertIn("Linking app", restored.stdout)
        self.assertEqual(self.output(), "42")
        self.assertEqual(self.digest(app), initial)

        signature = Path(str(app) + ".vix-signature")
        self.assertTrue(signature.read_text().startswith("native-link-publication-v3\n"))
        signature.unlink()
        self.assertIn("Linking app", self.build().stdout)
        previous_command_signature = signature.read_text().splitlines()[1]
        signature.write_text(previous_command_signature + "\n")
        self.assertIn("Linking app", self.build().stdout)
        signature.write_text("invalid\n")
        self.assertIn("Linking app", self.build().stdout)
        app.unlink()
        self.assertIn("Linking app", self.build().stdout)
        self.assertEqual(self.output(), "42")
        before = app.stat()
        changed_bytes = bytearray(app.read_bytes())
        changed_bytes[-1] ^= 1
        app.write_bytes(changed_bytes)
        os.utime(app, ns=(before.st_atime_ns, before.st_mtime_ns))
        self.assertIn("Linking app", self.build().stdout)
        self.assertEqual(self.output(), "42")
        self.assertIn("Up to date", self.build().stdout)

        self.build(profile=None)
        self.assertIn("Up to date", self.build().stdout)
        self.assertIn("Up to date", self.build(profile=None).stdout)

    def test_static_shared_and_transitive_consumers_follow_restored_bytes(self):
        (self.project / "vix.toml").write_text(
            'format = 1\n[project]\nname = "chain"\n'
            '[[targets]]\nname = "base"\nkind = "static"\nsources = ["base.cpp"]\n'
            '[[targets]]\nname = "middle"\nkind = "shared"\nsources = ["middle.cpp"]\n'
            '[targets.uses]\nprivate = ["base"]\n'
            '[[targets]]\nname = "app"\nkind = "executable"\nsources = ["main.cpp"]\n'
            '[targets.uses]\nprivate = ["middle"]\n'
            '[[targets]]\nname = "upper"\nkind = "static"\nsources = ["upper.cpp"]\n'
            '[targets.uses]\nprivate = ["base"]\n'
            '[[targets]]\nname = "static_app"\nkind = "executable"\n'
            'sources = ["static_main.cpp"]\n[targets.uses]\nprivate = ["upper"]\n')
        (self.project / "value.hpp").write_text('inline constexpr int value = 41;\n')
        (self.project / "base.cpp").write_text('#include "value.hpp"\nint base() { return value; }\n')
        (self.project / "middle.cpp").write_text('int base(); int middle() { return base()+1; }\n')
        (self.project / "upper.cpp").write_text('int base(); int upper() { return base()+10; }\n')
        (self.project / "main.cpp").write_text(
            '#include <cstdio>\nint middle(); int main() { std::printf("%d\\n", middle()); }\n')
        (self.project / "static_main.cpp").write_text(
            '#include <cstdio>\nint upper(); int main() { std::printf("%d\\n", upper()); }\n')
        header = self.project / "value.hpp"
        self.build("app")
        self.build("static_app")
        self.assertEqual((self.output(), self.output("static_app")), ("42", "51"))
        upper = self.artifact("libupper.a")
        upper_digest = self.digest(upper)
        for before, after, values in (("41", "42", ("43", "52")),
                                      ("42", "41", ("42", "51"))):
            self.replace_preserving_time(header, before, after)
            result = self.build("app")
            self.assertIn("Linking base", result.stdout)
            self.assertIn("Linking middle", result.stdout)
            self.assertIn("Linking app", result.stdout)
            self.assertTrue(self.artifact("libbase.a").is_file())
            self.assertTrue(self.artifact("libmiddle.so").is_file())
            self.assertEqual(self.output(), values[0])
            static_result = self.build("static_app")
            self.assertIn("Linking static_app", static_result.stdout)
            self.assertNotIn("Linking upper", static_result.stdout)
            self.assertEqual(self.digest(upper), upper_digest)
            self.assertEqual(self.output("static_app"), values[1])
        self.assertIn("Up to date", self.build("app").stdout)
        self.assertIn("Up to date", self.build("static_app").stdout)

    def test_private_shared_inputs_survive_independent_dependency_builds(self):
        self.environment["LD_LIBRARY_PATH"] = ""
        (self.project / "vix.toml").write_text(
            'format=1\n[project]\nname="shared-private-inputs"\n'
            '[[targets]]\nname="base"\nkind="shared"\nsources=["base.cpp"]\n'
            '[[targets]]\nname="middle"\nkind="shared"\nsources=["middle.cpp"]\nuses={private=["base"]}\n'
            '[[targets]]\nname="upper"\nkind="shared"\nsources=["upper.cpp"]\nuses={private=["middle"]}\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\nuses={private=["upper"]}\n')
        base = self.project / "base.cpp"
        base.write_text('int base(){return 41;} int extra(){return 0;}\n')
        (self.project / "middle.cpp").write_text('int base();int extra();int middle(){return base()+extra();}\n')
        (self.project / "upper.cpp").write_text('int middle();int upper(){return middle();}\n')
        (self.project / "main.cpp").write_text('#include <cstdio>\nint upper();int main(){std::printf("%d\\n",upper());}\n')
        self.build()
        self.assertEqual(self.output(), "41")
        middle = self.artifact("libmiddle.so")
        upper = self.artifact("libupper.so")
        original_middle, original_upper = self.digest(middle), self.digest(upper)
        self.replace_preserving_time(base, "41", "42")
        self.build("middle")
        self.build("upper")
        self.assertEqual((self.digest(middle), self.digest(upper)), (original_middle, original_upper))
        updated = self.build()
        self.assertIn("Linking app", updated.stdout)
        self.assertNotIn("Compiling ", updated.stdout)
        self.assertEqual(self.output(), "42")
        self.assertIn("Up to date", self.build().stdout)
        executable = self.digest(self.artifact("app"))
        self.replace_preserving_time(base, "extra", "spare")
        for target in ("middle", "upper"):
            attempted = subprocess.run([VIX, "build", target, "-r"], cwd=self.project,
                                       env=self.environment, capture_output=True, text=True, timeout=90)
            if attempted.returncode:
                self.assertIn("extra", attempted.stdout + attempted.stderr)
                break  # A stricter linker may reject the broken shared target itself.
        else:
            # The removed export changes middle's undefined symbol type;
            # the executable's direct shared input nevertheless stays identical.
            self.assertEqual(self.digest(upper), original_upper)
            for _ in range(2):
                failed = self.build(expected=1)
                self.assertIn("extra", failed.stdout + failed.stderr)
                self.assertNotIn("Compiling ", failed.stdout)
                self.assertEqual(self.digest(self.artifact("app")), executable)
        self.replace_preserving_time(base, "spare", "extra")
        self.replace_preserving_time(base, "42", "41")
        self.build()
        self.assertEqual(self.output(), "41")
        self.assertIn("Up to date", self.build().stdout)

    def test_compile_failure_then_cached_restore_relinks(self):
        self.write_executable()
        header = self.project / "value.hpp"
        self.build()
        self.replace_preserving_time(header, "41", "42")
        self.build()
        self.assertEqual(self.output(), "43")
        header.write_text("#error intentionally broken\n")
        self.build(expected=1)
        self.assertEqual(self.output(), "43")
        header.write_text('inline constexpr int value = 41;\n')
        restored = self.build()
        self.assertIn("Linking app", restored.stdout)
        self.assertEqual(self.output(), "42")

    def write_tool_wrapper(self, variable, executable, marker, status):
        wrapper = self.root / f"wrapped-{variable.lower()}"
        wrapper.write_text(
            '#!/bin/sh\n'
            f'for argument do\n  if [ "$argument" = "-###" ]; then exec {shlex.quote(executable)} "$@"; fi\ndone\n'
            'compile=0\noutput=0\n'
            'for argument do\n'
            '  if [ "$argument" = -c ]; then compile=1; fi\n'
            '  if [ "$argument" = -o ]; then output=1; fi\n'
            'done\n'
            f'if [ -f "{marker}" ] && '
            + ('[ "$output" = 1 ] && [ "$compile" = 0 ]' if variable == "CXX" else 'true')
            + f'; then exit {status}; fi\n'
            f'exec "{executable}" "$@"\n')
        wrapper.chmod(0o755)
        self.environment[variable] = str(wrapper)
        return wrapper

    def test_failed_link_after_restore_requires_retry_in_new_process(self):
        self.write_executable()
        marker = self.root / "fail-link"
        compiler = shutil.which(os.environ.get("CXX", "c++"))
        self.assertIsNotNone(compiler)
        self.write_tool_wrapper("CXX", compiler, marker, 73)
        header = self.project / "value.hpp"
        self.build()
        app = self.artifact("app")
        self.replace_preserving_time(header, "41", "42")
        self.build()
        self.assertEqual(self.output(), "43")
        prior = self.digest(app)
        self.replace_preserving_time(header, "42", "41")
        marker.touch()
        self.build(expected=1)
        self.assertEqual(self.digest(app), prior)
        marker.unlink()
        retry = self.build()
        self.assertIn("Linking app", retry.stdout)
        self.assertEqual(self.output(), "42")
        self.assertIn("Up to date", self.build().stdout)

    def test_conflicting_target_artifacts_are_rejected_before_execution(self):
        (self.project / "vix.toml").write_text(
            'format=1\n[project]\nname="artifact-collision"\n'
            '[[targets]]\nname="core"\nkind="static"\nsources=["core.cpp"]\n'
            '[[targets]]\nname="libcore.a"\nkind="executable"\nsources=["main.cpp"]\n')
        (self.project / "core.cpp").write_text('int value(){return 41;}\n')
        (self.project / "main.cpp").write_text('int main(){return 0;}\n')
        rejected = self.build(target="", expected=1)
        self.assertIn("conflicting artifact output paths", rejected.stdout + rejected.stderr)
        self.assertNotIn("Compiling ", rejected.stdout + rejected.stderr)
        self.assertFalse(list((self.project / ".vix/build").glob("*/backend/libcore.a")))

    def test_legacy_link_receipt_is_requalified_without_compilation(self):
        self.write_executable()
        self.build()
        program = self.artifact("app")
        receipt = program.with_name(program.name + ".vix-signature")
        for version in (1, 2):
            with self.subTest(version=version):
                current = receipt.read_text()
                self.assertTrue(current.startswith("native-link-publication-v3\n"))
                receipt.write_text(current.replace("native-link-publication-v3\n", f"native-link-publication-v{version}\n", 1))
                requalified = self.build()
                self.assertIn("Linking app", requalified.stdout + requalified.stderr)
                self.assertNotIn("Compiling ", requalified.stdout + requalified.stderr)
                self.assertEqual(self.output(), "42")
                self.assertTrue(receipt.read_text().startswith("native-link-publication-v3\n"))
                self.assertIn("Up to date", self.build().stdout)

    def test_artifacts_cannot_overwrite_another_targets_receipt(self):
        (self.project / "vix.toml").write_text(
            'format=1\n[project]\nname="receipt-alias"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
            '[[targets]]\nname="app.vix-signature"\nkind="executable"\nsources=["main.cpp"]\n')
        (self.project / "main.cpp").write_text('int main(){return 0;}\n')
        rejected = self.build(target="", expected=1)
        self.assertIn("conflicting artifact output paths", rejected.stdout + rejected.stderr)
        self.assertNotIn("Compiling ", rejected.stdout + rejected.stderr)

    def test_link_staging_cannot_alias_a_declared_artifact(self):
        source = self.root / "fixed-clock.c"
        library = self.root / "fixed-clock.so"
        source.write_text(r"""#define _GNU_SOURCE
#include <time.h>
#include <dlfcn.h>
#include <string.h>
#include <unistd.h>
int clock_gettime(clockid_t id, struct timespec *value){
 if(id==CLOCK_MONOTONIC){value->tv_sec=1;value->tv_nsec=234567890;return 0;}
 int(*real_clock)(clockid_t,struct timespec*);void *symbol=dlsym(RTLD_NEXT,"clock_gettime");
 _Static_assert(sizeof(real_clock)==sizeof(symbol),"POSIX function pointers");
 memcpy(&real_clock,&symbol,sizeof(real_clock));if(!real_clock)_exit(125);
 return real_clock(id,value);
}
""")
        compiler = shutil.which("cc") or shutil.which("clang")
        self.assertIsNotNone(compiler)
        subprocess.run([compiler, "-shared", "-fPIC", str(source), "-ldl", "-o", str(library)],
                       capture_output=True, check=True, timeout=30)
        core = ('format=1\n[project]\nname="temporary-alias"\n'
                '[[targets]]\nname="z"\nkind="static"\nsources=["core.cpp"]\n')
        (self.project / "vix.toml").write_text(core +
            '[[targets]]\nname="libz.a.vix-tmp-1234567890-0"\nkind="executable"\nsources=["main.cpp"]\n')
        (self.project / "core.cpp").write_text('int value(){return 41;}\n')
        (self.project / "main.cpp").write_text('int main(){return 0;}\n')
        self.environment["LD_PRELOAD"] = str(library)
        try:
            self.build(target="")
        finally:
            self.environment.pop("LD_PRELOAD", None)
        archive = self.artifact("libz.a")
        self.assertTrue(archive.read_bytes().startswith(b"!<arch>\n"))
        program = self.artifact("libz.a.vix-tmp-1234567890-0")
        self.assertEqual(subprocess.run([str(program)], capture_output=True, timeout=10).returncode, 0)
        (self.project / "vix.toml").write_text(core)
        self.assertIn("Up to date", self.build("z").stdout)
        self.assertFalse(list((self.project / ".vix/build").rglob(".vix-tmp-*")))

    def test_archive_members_are_stable_across_cold_builds_and_restoration(self):
        (self.project / "vix.toml").write_text(
            'format=1\n[project]\nname="reproducible-archive"\n'
            '[[targets]]\nname="base"\nkind="static"\nsources=["base.cpp"]\n')
        source = self.project / "base.cpp"
        source.write_text('int value(){return 41;}\n')
        self.build("base")
        archive = self.artifact("libbase.a")
        listing = subprocess.run(["ar", "t", str(archive)], capture_output=True, text=True, check=True)
        self.assertEqual(listing.stdout, "base.cpp.0.o\n")
        first = self.digest(archive)
        cold = subprocess.run([VIX, "build", "base", "-r", "--clean"], cwd=self.project,
                              env=self.environment, capture_output=True, text=True, timeout=60)
        self.assertEqual(cold.returncode, 0, cold.stdout + cold.stderr)
        self.assertEqual(self.digest(archive), first)
        self.replace_preserving_time(source, "41", "42")
        self.build("base")
        self.assertNotEqual(self.digest(archive), first)
        self.replace_preserving_time(source, "42", "41")
        restored = self.build("base")
        self.assertNotIn("Compiling ", restored.stdout + restored.stderr)
        self.assertEqual(self.digest(archive), first)
        self.assertIn("Up to date", self.build("base").stdout)
        self.assertFalse(list((self.project / ".vix/build").rglob("*.vix-tmp-*")))

    def test_failed_archive_after_restore_requires_retry(self):
        (self.project / "vix.toml").write_text(
            'format = 1\n[project]\nname = "archive"\n'
            '[[targets]]\nname = "base"\nkind = "static"\nsources = ["base.cpp"]\n')
        header = self.project / "value.hpp"
        header.write_text('inline constexpr int value = 41;\n')
        (self.project / "base.cpp").write_text('#include "value.hpp"\nint base() { return value; }\n')
        marker = self.root / "fail-archive"
        archiver = shutil.which(os.environ.get("AR", "ar"))
        self.assertIsNotNone(archiver)
        self.write_tool_wrapper("AR", archiver, marker, 74)
        self.build("base")
        archive = self.artifact("libbase.a")
        self.replace_preserving_time(header, "41", "42")
        self.build("base")
        prior = self.digest(archive)
        self.replace_preserving_time(header, "42", "41")
        marker.touch()
        self.build("base", expected=1)
        self.assertEqual(self.digest(archive), prior)
        marker.unlink()
        self.assertIn("Linking base", self.build("base").stdout)
        self.assertNotEqual(self.digest(archive), prior)
        self.assertIn("Up to date", self.build("base").stdout)

    def test_interrupted_link_does_not_certify_old_artifact(self):
        self.write_executable()
        compiler = shutil.which(os.environ.get("CXX", "c++"))
        self.assertIsNotNone(compiler)
        trigger = self.root / "pause-link"
        marker = self.root / "link-produced"
        wrapper = self.root / "pausing-cxx"
        wrapper.write_text(
            '#!/bin/sh\n'
            f'for argument do\n  if [ "$argument" = "-###" ]; then exec {shlex.quote(compiler)} "$@"; fi\ndone\n'
            'compile=0\noutput=0\n'
            'for argument do\n'
            '  if [ "$argument" = -c ]; then compile=1; fi\n'
            '  if [ "$argument" = -o ]; then output=1; fi\n'
            'done\n'
            f'if [ -f "{trigger}" ] && [ "$output" = 1 ] && '
            '[ "$compile" = 0 ]; then\n'
            f'  "{compiler}" "$@" || exit $?\n'
            f'  touch "{marker}"\n'
            '  while :; do sleep 1; done\n'
            'fi\n'
            f'exec "{compiler}" "$@"\n')
        wrapper.chmod(0o755)
        self.environment["CXX"] = str(wrapper)
        header = self.project / "value.hpp"
        self.build()
        app = self.artifact("app")
        self.replace_preserving_time(header, "41", "42")
        self.build()
        prior = self.digest(app)
        self.replace_preserving_time(header, "42", "41")
        trigger.touch()
        process = subprocess.Popen([VIX, "build", "app", "-r"],
                                   cwd=self.project, env=self.environment,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   start_new_session=True)
        try:
            deadline = time.monotonic() + 20
            while not marker.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.02)
            self.assertTrue(marker.exists(), "link did not reach the publication boundary")
            os.killpg(process.pid, signal.SIGINT)
            output, error = process.communicate(timeout=15)
            self.assertEqual(process.returncode, 130, (output, error))
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
                process.communicate(timeout=5)
        trigger.unlink()
        self.assertEqual(self.digest(app), prior)
        self.assertFalse(list((self.project / ".vix" / "build").rglob("*.vix-tmp-*")))
        self.assertIn("Linking app", self.build().stdout)
        self.assertEqual(self.output(), "42")

    def test_link_input_changed_after_planning_is_rejected(self):
        self.write_executable()
        compiler = shutil.which(os.environ.get("CXX", "c++"))
        self.assertIsNotNone(compiler)
        trigger = self.root / "pause-link"
        marker = self.root / "link-produced"
        gate = self.root / "hold-link"
        wrapper = self.root / "gated-cxx"
        wrapper.write_text(
            '#!/bin/sh\n'
            f'for argument do\n  if [ "$argument" = "-###" ]; then exec {shlex.quote(compiler)} "$@"; fi\ndone\n'
            'compile=0\noutput=0\n'
            'for argument do\n'
            '  if [ "$argument" = -c ]; then compile=1; fi\n'
            '  if [ "$argument" = -o ]; then output=1; fi\n'
            'done\n'
            f'if [ -f "{trigger}" ] && [ "$output" = 1 ] && '
            '[ "$compile" = 0 ]; then\n'
            f'  "{compiler}" "$@" || exit $?\n'
            f'  touch "{marker}"\n'
            f'  while [ -f "{gate}" ]; do sleep 0.02; done\n'
            '  exit 0\n'
            'fi\n'
            f'exec "{compiler}" "$@"\n')
        wrapper.chmod(0o755)
        self.environment["CXX"] = str(wrapper)
        self.build()
        app = self.artifact("app")
        prior = self.digest(app)
        self.replace_preserving_time(self.project / "value.hpp", "41", "42")
        trigger.touch()
        gate.touch()
        process = subprocess.Popen([VIX, "build", "app", "-r"],
                                   cwd=self.project, env=self.environment,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        try:
            deadline = time.monotonic() + 20
            while not marker.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.02)
            self.assertTrue(marker.exists(), "link did not reach the input validation boundary")
            objects = list((self.project / ".vix" / "build").glob(
                "*/backend/objects/app/extra.cpp.1.o"))
            self.assertEqual(len(objects), 1, objects)
            observed = objects[0].stat()
            changed = bytearray(objects[0].read_bytes())
            changed[-1] ^= 1
            objects[0].write_bytes(changed)
            os.utime(objects[0], ns=(observed.st_atime_ns, observed.st_mtime_ns))
            gate.unlink()
            stdout, stderr = process.communicate(timeout=15)
            self.assertNotEqual(process.returncode, 0, (stdout, stderr))
            self.assertIn(b"native link input changed during build", stderr)
        finally:
            gate.unlink(missing_ok=True)
            if process.poll() is None:
                process.kill()
                process.communicate(timeout=5)
        trigger.unlink()
        self.assertEqual(self.digest(app), prior)
        self.assertIn("Linking app", self.build().stdout)
        self.assertEqual(self.output(), "43")


if __name__ == "__main__":
    unittest.main()
