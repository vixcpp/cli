#!/usr/bin/env python3
"""Check standalone Build output ownership and failure preservation on Linux."""

import hashlib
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


@unittest.skipUnless(sys.platform.startswith("linux"), "Linux publication contract")
class StandalonePublication(unittest.TestCase):
    def setUp(self):
        self.workspace = tempfile.TemporaryDirectory(prefix="vix-standalone-output-")
        self.root = Path(self.workspace.name)
        (self.root / "home").mkdir()
        self.compiler = shutil.which("g++")
        self.assertIsNotNone(self.compiler)
        self.env = dict(os.environ, HOME=str(self.root / "home"),
                        NO_COLOR="1", CCACHE_DISABLE="1", CXX=self.compiler)
        self.source = self.root / "main.cpp"
        self.source.write_text(
            '#include <cstdio>\nint main() { std::puts("PUBLISHED_OK"); }\n')

    def tearDown(self):
        self.workspace.cleanup()

    def build(self, *args, env=None):
        return subprocess.run([VIX, "build", "main.cpp", *map(str, args)],
                              cwd=self.root, env=env or self.env, text=True,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              timeout=35, check=False)

    def digest(self, path):
        return hashlib.sha256(path.read_bytes()).hexdigest()

    def test_default_output_repeated_build_and_run_policy(self):
        first = self.build()
        self.assertEqual(first.returncode, 0, first.stderr)
        output = self.root / "main"
        self.assertTrue(output.is_file() and os.access(output, os.X_OK))
        self.assertIn("Finished debug build", first.stdout)
        self.assertIn("Output ./main", first.stdout)
        executed = subprocess.run([str(output)], cwd=self.root, text=True,
                                  capture_output=True, check=False)
        self.assertEqual((executed.returncode, executed.stdout.strip()),
                         (0, "PUBLISHED_OK"))
        before = (self.digest(output), output.stat().st_mtime_ns)
        repeated = self.build()
        self.assertEqual(repeated.returncode, 0, repeated.stderr)
        self.assertIn("Up to date main", repeated.stdout)
        self.assertNotIn("Compiling", repeated.stdout + repeated.stderr)
        self.assertEqual((self.digest(output), output.stat().st_mtime_ns), before)

        self.source.write_text(self.source.read_text().replace(
            "PUBLISHED_OK", "REBUILT_OK"))
        replacement = self.build()
        self.assertEqual(replacement.returncode, 0, replacement.stderr)
        replaced = subprocess.run([str(output)], cwd=self.root, text=True,
                                  capture_output=True, check=False)
        self.assertEqual((replaced.returncode, replaced.stdout.strip()),
                         (0, "REBUILT_OK"))

        run_source = self.root / "run_only.cpp"
        run_source.write_text("int main() { return 0; }\n")
        run = subprocess.run([VIX, "run", "run_only.cpp", "--diagnostics=off"],
                             cwd=self.root, env=self.env, text=True,
                             capture_output=True, timeout=35, check=False)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertFalse((self.root / "run_only").exists())

    def test_explicit_paths_and_release_compiler_flags(self):
        (self.root / "bin with spaces").mkdir()
        wrapper = self.root / "record-cxx"
        log = self.root / "compiler-argv"
        wrapper.write_text(
            "#!/bin/sh\n"
            f'printf "%s\\n" "$@" >> "{log}"\n'
            f'exec "{self.compiler}" "$@"\n')
        wrapper.chmod(0o755)
        env = dict(self.env, CXX=str(wrapper))
        result = self.build("-r", "-o", "bin with spaces/server app", env=env)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Finished release build", result.stdout)
        self.assertIn("Output ./bin with spaces/server app", result.stdout)
        self.assertIn("-O3", log.read_text())
        self.assertIn("-DNDEBUG", log.read_text())
        output = self.root / "bin with spaces/server app"
        executed = subprocess.run([str(output)], cwd=self.root, text=True,
                                  capture_output=True, check=False)
        self.assertEqual((executed.returncode, executed.stdout.strip()),
                         (0, "PUBLISHED_OK"))
        absolute = self.root / "absolute app"
        explicit = self.build("--out", absolute)
        self.assertEqual(explicit.returncode, 0, explicit.stderr)
        self.assertTrue(os.access(absolute, os.X_OK))

    def test_unrelated_destinations_and_collisions_are_preserved(self):
        guard = self.root / "guard"
        guard.write_text("GUARD")
        (self.root / "link").symlink_to(guard)
        (self.root / "directory").mkdir()
        hardlink = self.root / "hardlink"
        os.link(self.source, hardlink)
        before = self.source.read_bytes()
        for destination in ("guard", "link", "directory", "hardlink",
                            "main.cpp", "missing/app"):
            result = self.build("-o", destination)
            self.assertNotEqual(result.returncode, 0, destination)
            self.assertIn("error[B0000]", result.stderr)
        self.assertEqual(guard.read_text(), "GUARD")
        self.assertTrue((self.root / "link").is_symlink())
        self.assertEqual(self.source.read_bytes(), before)
        self.assertFalse((self.root / "missing").exists())

    def test_failed_and_cancelled_compilation_preserve_prior_executable(self):
        self.assertEqual(self.build().returncode, 0)
        output = self.root / "main"
        before = self.digest(output)
        original = self.source.read_text()
        self.source.write_text("int main() { this is invalid; }\n")
        failed = self.build()
        self.assertNotEqual(failed.returncode, 0)
        self.assertEqual(self.digest(output), before)
        self.source.write_text(original)

        marker = self.root / "compiler.started"
        wrapper = self.root / "slow-cxx"
        wrapper.write_text(
            "#!/bin/sh\n"
            f'printf started > "{marker}"\n'
            "sleep 30\n"
            f'exec "{self.compiler}" "$@"\n')
        wrapper.chmod(0o755)
        process = subprocess.Popen([VIX, "build", "main.cpp"], cwd=self.root,
                                   env=dict(self.env, CXX=str(wrapper)),
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   start_new_session=True)
        try:
            deadline = time.monotonic() + 15
            while not marker.exists() and process.poll() is None and \
                    time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertTrue(marker.exists(), "compiler did not start")
            os.killpg(process.pid, signal.SIGINT)
            process.communicate(timeout=10)
            self.assertEqual(process.returncode, 130)
            self.assertEqual(self.digest(output), before)
            self.assertFalse(list(self.root.glob(".vix-output-tmp-*")))
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
                process.communicate(timeout=5)

    def test_modified_owned_output_is_not_replaced(self):
        self.assertEqual(self.build("-o", "owned").returncode, 0)
        owned = self.root / "owned"
        owned.write_text("USER CHANGE")
        result = self.build("-o", "owned")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("changed outside Vix", result.stderr)
        self.assertEqual(owned.read_text(), "USER CHANGE")

        self.assertEqual(self.build("-o", "receipt-target").returncode, 0)
        receipts = list(self.root.glob(".vix-output-*.json"))
        self.assertEqual(len(receipts), 2)
        target_receipt = next(path for path in receipts
                              if 'receipt-target' in path.read_text())
        target_receipt.write_text("not a Vix receipt")
        rejected = self.build("-o", "receipt-target")
        self.assertNotEqual(rejected.returncode, 0)
        self.assertIn("invalid or unrelated ownership receipt", rejected.stderr)

    def test_concurrent_profile_publication(self):
        output = self.root / "shared"
        processes = [subprocess.Popen(
            [VIX, "build", "main.cpp", *profile, "-o", str(output)],
            cwd=self.root, env=self.env, text=True,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            for profile in ((), ("-r",))]
        for process in processes:
            stdout, stderr = process.communicate(timeout=40)
            self.assertEqual(process.returncode, 0, (stdout, stderr))
        executed = subprocess.run([str(output)], cwd=self.root, text=True,
                                  capture_output=True, check=False)
        self.assertEqual((executed.returncode, executed.stdout.strip()),
                         (0, "PUBLISHED_OK"))
        self.assertEqual(self.build("-o", output).returncode, 0)


if __name__ == "__main__":
    unittest.main(verbosity=2)
