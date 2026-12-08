"""Actual creation commands; SDK-backed execution is separately provisioned by the test runner."""

import os
import pathlib
import resource
import signal
import shutil
import subprocess
import sys
import tempfile
import unittest

VIX = str(pathlib.Path(sys.argv.pop(1)).resolve())


class Creation(unittest.TestCase):
    def setUp(self):
        self.workspace = tempfile.TemporaryDirectory(prefix="vix-new-init-")
        self.root = pathlib.Path(self.workspace.name)
        self.env = dict(os.environ, NO_COLOR="1", HOME=str(self.root))

    def tearDown(self):
        self.root.chmod(0o700)
        self.workspace.cleanup()

    def cli(self, *args, cwd=None, status=0):
        result = subprocess.run(
            [VIX, *args],
            cwd=cwd or self.root,
            env=self.env,
            capture_output=True,
            timeout=90,
        )
        self.assertEqual(
            result.returncode, status, (args, result.stdout, result.stderr)
        )
        if "new" in args or "init" in args or "fmt" in args:
            self.assertNotIn(b"\x1b", result.stdout + result.stderr)
        return result

    def test_new_minimal_and_execution(self):
        self.cli("new", "parent space/hello/")
        project = self.root / "parent space/hello"
        self.assertEqual(
            sorted(p.relative_to(project).as_posix() for p in project.rglob("*")),
            ["src", "src/main.cpp", "vix.toml"],
        )
        source = project / "src/main.cpp"
        self.assertIn(b'vix::print("Hello, world!")', source.read_bytes())
        self.assertIn("cxx-standard = 'c++20'", (project / "vix.toml").read_text())
        sdk = os.environ.get("VIX_TEST_SDK_PREFIX")
        if not sdk:
            self.skipTest(
                "SDK execution unavailable: set test-only VIX_TEST_SDK_PREFIX"
            )
        self.env["CMAKE_PREFIX_PATH"] = sdk
        self.cli("build", cwd=project)
        result = self.cli("run", cwd=project)
        self.assertIn(b"Hello, world!", result.stdout.splitlines())
        backend = shutil.which("clang-format")
        if not backend:
            self.skipTest("clang-format unavailable; build and run executed")
        version = subprocess.check_output([backend, "--version"])
        if b"version 18." not in version:
            self.skipTest("clang-format 18 unavailable; build and run executed")
        before = source.read_bytes(), source.stat().st_mtime_ns
        checked = self.cli("fmt", "--check", cwd=project)
        self.assertIn(b"1 unchanged", checked.stdout)
        self.assertEqual(before, (source.read_bytes(), source.stat().st_mtime_ns))

    def test_repeat_conflicts_and_empty_destination(self):
        destination = self.root / "existing"
        destination.mkdir()
        self.cli("new", str(destination))
        before = (destination / "src/main.cpp").read_bytes()
        self.cli("new", str(destination), status=1)
        self.assertEqual((destination / "src/main.cpp").read_bytes(), before)
        occupied = self.root / "occupied"
        occupied.mkdir()
        (occupied / "keep").write_text("preserved")
        self.cli("new", "occupied", status=1)
        self.assertEqual(list(occupied.iterdir()), [occupied / "keep"])
        self.cli("new", str(occupied / "keep"), status=1)

    def test_init_preserves_layout_and_legacy(self):
        for name in ["source.cpp", "vix.json", "vix.app"]:
            (self.root / name).write_bytes(b"unaltered\n")
        before = {
            p.name: (p.read_bytes(), p.stat().st_mtime_ns) for p in self.root.iterdir()
        }
        self.cli("init")
        text = (self.root / "vix.toml").read_text()
        self.assertNotIn("[[targets]]", text)
        for name, value in before.items():
            p = self.root / name
            self.assertEqual(value, (p.read_bytes(), p.stat().st_mtime_ns))
        self.assertEqual(len(list(self.root.iterdir())), 4)
        self.cli("init", status=1)

    def test_all_authority_kinds_refused(self):
        for name in ["vix.toml", "CMakeLists.txt"]:
            for kind in ["file", "directory", "dangling-link"]:
                path = self.root / name
                if kind == "file":
                    path.write_bytes(b"original")
                elif kind == "directory":
                    path.mkdir()
                else:
                    path.symlink_to(self.root / "absent")
                self.cli("init", status=1)
                self.assertEqual(list(self.root.iterdir()), [path])
                if kind == "directory":
                    path.rmdir()
                else:
                    path.unlink()

    def test_unsafe_links_and_permissions(self):
        actual = self.root / "actual"
        actual.mkdir()
        (self.root / "linked").symlink_to(actual, target_is_directory=True)
        self.cli("new", "linked/new", status=1)
        self.cli("new", "linked/../bad", status=1)
        self.assertEqual(list(actual.iterdir()), [])
        self.assertFalse((self.root / "bad").exists())
        self.root.chmod(0o500)
        try:
            self.cli("new", "denied", status=1)
            self.cli("init", status=1)
        finally:
            self.root.chmod(0o700)
        self.assertFalse((self.root / "vix.toml").exists())

    def test_partial_write_failure_cleanup(self):
        def limited():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (32, 32))

        for args in [("new", "nested/failed"), ("init",)]:
            preserved = self.root / "keep.cpp"
            preserved.write_bytes(b"user source")
            result = subprocess.run(
                [VIX, *args],
                cwd=self.root,
                env=self.env,
                capture_output=True,
                timeout=30,
                preexec_fn=limited,
            )
            self.assertEqual(result.returncode, 1, (result.stdout, result.stderr))
            self.assertIn(b"error[", result.stderr)
            self.assertEqual(preserved.read_bytes(), b"user source")
            self.assertEqual(list(self.root.iterdir()), [preserved])

    def test_competing_invocations(self):
        for index in range(3):
            destination = self.root / ("race" + str(index))
            processes = [
                subprocess.Popen(
                    [VIX, "new", str(destination)],
                    cwd=self.root,
                    env=self.env,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                )
                for _ in range(2)
            ]
            captures = [p.communicate(timeout=30) for p in processes]
            self.assertEqual(sorted(p.returncode for p in processes), [0, 1], captures)
            self.assertEqual(
                sorted(p.name for p in destination.iterdir()), ["src", "vix.toml"]
            )
            self.assertIn(b"vix::print", (destination / "src/main.cpp").read_bytes())

    def test_arguments_names_and_global_output(self):
        for args in [
            ("new",),
            ("new", "a", "b"),
            ("new", "--force"),
            ("init", "path"),
            ("init", "--dir", "."),
        ]:
            self.cli(*args, status=2)
        for name in ["-bad", "bad:name", "bad name", "all", "clean", "help", "install"]:
            self.cli("new", "./" + name, status=1)
            self.assertFalse((self.root / name).exists())
        quiet = self.cli("--quiet", "new", "quiet")
        self.assertEqual(quiet.stdout, b"")
        quiet = self.cli("--quiet", "init")
        self.assertEqual(quiet.stdout, b"")
        self.cli("--verbose", "new", "verbose")
        for command in ["new", "init"]:
            self.cli(command, "--help")


if __name__ == "__main__":
    unittest.main()
