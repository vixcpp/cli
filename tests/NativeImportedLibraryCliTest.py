"""Prebuilt native inputs retain content identity and development watch coverage."""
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


@unittest.skipUnless(sys.platform.startswith("linux"), "native backend currently supports Linux")
class NativeImportedLibraryCommands(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="vix-import-cli-")
        self.addCleanup(self.temporary.cleanup)
        self.base = Path(self.temporary.name)
        self.root = self.base / "consumer"
        self.root.mkdir()
        self.producer = self.base / "producer"
        self.producer.mkdir()
        self.environment = dict(os.environ, HOME=str(self.base / "home"),
                                XDG_CACHE_HOME=str(self.base / "cache"), NO_COLOR="1",
                                VIX_SELECTED_SDK_PREFIX=str(self.base / "no-sdk"),
                                DEBUGINFOD_URLS="")
        for variable, name in (("CXX", "g++"), ("CC", "gcc"), ("AR", "ar")):
            self.environment[variable] = shutil.which(name)
            self.assertIsNotNone(self.environment[variable])
        (self.producer / "vix.toml").write_text('format=2\n[project]\nname="provider"\n'
            '[[targets]]\nname="core"\nkind="static"\nsources=["value.cpp"]\n')
        self.archives = {}
        for value in (41, 42):
            (self.producer / "value.cpp").write_text(f'int value(){{return {value};}}\n')
            self.command("build", "core", "-r", cwd=self.producer)
            archive = list((self.producer / ".vix/build").glob("*/backend/libcore.a"))
            self.assertEqual(len(archive), 1)
            self.archives[value] = archive[0].read_bytes()
        self.imported = self.root / ".cache/vendor/library.data"
        self.imported.parent.mkdir(parents=True)
        self.imported.write_bytes(self.archives[41])
        self.manifest()
        (self.root / "main.cpp").write_text('#include <iostream>\nint value();\n'
            'int main(){std::cout<<"LIB_VALUE="<<value()<<"\\n";}\n')

    def command(self, *arguments, cwd=None, expected=0):
        result = subprocess.run([VIX, *arguments], cwd=cwd or self.root,
                                env=self.environment, capture_output=True, text=True, timeout=90)
        if expected == 0:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout + result.stderr

    def manifest(self, artifact=".cache/vendor/library.data"):
        (self.root / "vix.toml").write_text('format=2\n[project]\nname="consumer"\n'
            f'[[targets]]\nname="vendor"\nkind="static"\nartifact="{artifact}"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
            'uses={private=["vendor"]}\n[[tests]]\nname="consumer"\ntarget="app"\n')

    def replace(self, destination, value):
        temporary = destination.with_name(destination.name + ".incoming")
        temporary.write_bytes(self.archives[value])
        os.replace(temporary, destination)

    def test_unselected_imports_and_conditional_workspace_inputs(self):
        missing = self.root / "unavailable.data"
        (self.root / "main.cpp").write_text('#include <cstdio>\n#ifdef HAS_IMPORTED\n'
            'int value();int main(){std::printf("OPTIONAL=%d\\n",value());}\n'
            '#else\nint main(){std::puts("OPTIONAL=0");}\n#endif\n')
        manifest = self.root / "vix.toml"
        app = '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
        manifest.write_text('format=2\n[project]\nname="unused-import"\n'
            '[[targets]]\nname="vendor"\nkind="static"\nartifact="unavailable.data"\n' + app)
        self.assertIn("OPTIONAL=0", self.command("run", "app", "-r", "--diagnostics=off"))
        self.assertIn("Up to date", self.command("build", "app", "-r"))
        self.assertFalse(missing.exists())
        self.assertIn("imported artifact file does not exist", self.command("build", "vendor", "-r", expected=1))
        outside = self.base / "outside.a"
        outside.write_bytes(self.archives[41])
        missing.symlink_to(outside)
        self.assertIn("resolves outside project root", self.command("build", "app", "-r", expected=1))
        missing.unlink()
        member = self.root / "member"
        member.mkdir()
        (member / "vix.toml").write_text('format=2\n[project]\nname="optional-member"\n'
            '[[targets]]\nname="vendor"\nkind="static"\nartifact="library.data"\n'
            'definitions={public=["HAS_IMPORTED"]}\n')
        def selection(enabled):
            manifest.write_text('format=2\n[project]\nname="optional-workspace"\nfeatures=' +
                ('["vendor"]' if enabled else '[]') + '\n[[features]]\nname="vendor"\n'
                '[[workspace.members]]\nname="member"\npath="member"\n' + app +
                '[[targets.local-uses]]\nmember="member"\ntarget="vendor"\nvisibility="private"\nrequires-features=["vendor"]\n'
                '[[tests]]\nname="consumer"\ntarget="app"\n')
        selection(False)
        self.assertIn("OPTIONAL=0", self.command("run", "app", "-r", "--diagnostics=off"))
        selection(True)
        self.assertIn("imported artifact file does not exist", self.command("build", "app", "-r", expected=1))
        (member / "library.data").write_bytes(self.archives[41])
        self.assertIn("OPTIONAL=41", self.command("run", "app", "-r", "--diagnostics=off"))
        self.assertIn("1 passed, 0 failed", self.command("test", "-r", "--diagnostics=off"))
        self.assertIn("Up to date", self.command("build", "app", "-r"))
        (member / "library.data").unlink()
        failed = self.command("run", "app", "-r", "--diagnostics=off", expected=1)
        self.assertIn("imported artifact file does not exist", failed)
        self.assertNotIn("OPTIONAL=41", failed)
        selection(False)
        self.assertIn("OPTIONAL=0", self.command("run", "app", "-r", "--diagnostics=off"))
        self.assertIn("Up to date", self.command("build", "app", "-r"))
        manifest.write_text('format=2\n[project]\nname="c-with-unused-cxx-import"\n'
            '[[targets]]\nname="vendor"\nkind="static"\nartifact="unavailable.data"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.c"]\n')
        (self.root / "main.c").write_text('#include <stdio.h>\nint main(void){puts("C_ONLY");}\n')
        self.environment["CXX"] = "/missing-unused-cxx"
        self.assertIn("C_ONLY", self.command("run", "app", "-r", "--diagnostics=off"))
        self.assertIn("Up to date", self.command("build", "app", "-r"))

    def test_restore_imported_bytes_relinks_without_recompilation(self):
        self.command("build", "app", "-r")
        self.assertIn("LIB_VALUE=41", self.command("run", "app", "-r", "--diagnostics=off"))
        self.assertIn("Up to date", self.command("build", "app", "-r"))
        original = self.imported.stat()
        for value in (42, 41, 42):
            self.replace(self.imported, value)
            os.utime(self.imported, ns=(original.st_atime_ns, original.st_mtime_ns))
            rebuilt = self.command("build", "app", "-r")
            self.assertIn("Linking app", rebuilt)
            self.assertNotIn("Compiling ", rebuilt)
            self.assertIn(f"LIB_VALUE={value}", self.command("run", "app", "-r", "--diagnostics=off"))
        self.command("test", "-r", "--diagnostics=off")
        self.command("test", "-r", "--diagnostics=off")
        self.replace(self.imported, 42)
        self.assertIn("Up to date", self.command("build", "app", "-r"))

    def start_dev(self, target="app"):
        output = self.base / "dev-output"
        stream = output.open("wb")
        process = subprocess.Popen([VIX, "dev", target, "-r", "--diagnostics=off"],
                                   cwd=self.root, env=self.environment, stdout=stream,
                                   stderr=subprocess.STDOUT, start_new_session=True)
        def stop():
            if process.poll() is None:
                process.send_signal(signal.SIGINT)
                try:
                    process.wait(timeout=10)
                except subprocess.TimeoutExpired:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.wait(timeout=5)
            stream.close()
        self.addCleanup(stop)
        return process, output

    def wait_output(self, process, output, needle, after=0):
        deadline = time.monotonic() + 45
        while time.monotonic() < deadline:
            text = output.read_text(errors="replace")
            if needle in text[after:]:
                return len(text)
            if process.poll() is not None:
                self.fail(f"dev exited {process.returncode}: {text}")
            time.sleep(0.02)
        self.fail(f"dev did not observe {needle!r}: {output.read_text(errors='replace')}")

    def test_dev_observes_declared_inputs_and_manifest_path_changes(self):
        process, output = self.start_dev()
        position = self.wait_output(process, output, "LIB_VALUE=41")
        self.replace(self.imported, 42)
        position = self.wait_output(process, output, "LIB_VALUE=42", position)
        second = self.imported.with_name("other.data")
        second.write_bytes(self.archives[41])
        self.manifest(".cache/vendor/other.data")
        position = self.wait_output(process, output, "LIB_VALUE=41", position)
        self.replace(second, 42)
        self.wait_output(process, output, "LIB_VALUE=42", position)

    def test_dev_recovers_when_a_declared_archive_is_initially_missing(self):
        self.imported.unlink()
        process, output = self.start_dev()
        position = self.wait_output(process, output, "imported artifact file does not exist")
        self.replace(self.imported, 42)
        self.wait_output(process, output, "LIB_VALUE=42", position)

    def test_dev_recovers_a_missing_member_and_watches_its_sources(self):
        (self.root / "vix.toml").write_text('format=2\n[project]\nname="workspace"\n'
            '[[workspace.members]]\nname="member"\npath=".cache/member"\n')
        process, output = self.start_dev("member::app")
        position = self.wait_output(process, output, "workspace member directory is unavailable")
        member = self.root / ".cache/member"
        member.mkdir()
        (member / "vix.toml").write_text('format=2\n[project]\nname="member"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n')
        source = member / "main.cpp"
        source.write_text('#include <iostream>\nint main(){std::cout<<"LIB_VALUE=71\\n";}\n')
        position = self.wait_output(process, output, "LIB_VALUE=71", position)
        source.write_text(source.read_text().replace("71", "72"))
        self.wait_output(process, output, "LIB_VALUE=72", position)


if __name__ == "__main__":
    unittest.main()
