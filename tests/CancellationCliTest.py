"""Interrupt an installed-style external CMake test during build and execution."""

import os
import pathlib
import signal
import subprocess
import sys
import tempfile
import time
import unittest

VIX = str(pathlib.Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(os.name == "posix", "terminal process groups require POSIX")
class Cancellation(unittest.TestCase):
    def setUp(self):
        self.workspace = tempfile.TemporaryDirectory(prefix="vix-cancel-")
        self.root = pathlib.Path(self.workspace.name)
        self.env = dict(os.environ, NO_COLOR="1", CCACHE_DISABLE="1")
        (self.root / "home").mkdir()
        self.env["HOME"] = str(self.root / "home")

    def tearDown(self):
        self.workspace.cleanup()

    def interrupt(self, project, marker):
        process = subprocess.Popen(
            [VIX, "test", "--dir", str(project), "--ctest", "--output-on-failure"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=self.env,
            start_new_session=True,
        )
        try:
            deadline = time.monotonic() + 20
            while not marker.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertTrue(marker.exists(), "operation did not reach the expected stage")
            os.killpg(process.pid, signal.SIGINT)
            stdout, stderr = process.communicate(timeout=10)
            self.assertEqual(process.returncode, 130, (stdout, stderr))
            self.assertNotIn(b"error[B0000]", stderr)
            self.assertNotIn(b"Build failed", stderr)
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
                process.communicate(timeout=5)

    def test_external_build_interruption(self):
        project = self.root / "build"
        project.mkdir()
        marker = project / "started"
        (project / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.20)\n"
            "project(cancel_build LANGUAGES CXX)\n"
            "add_custom_target(slow ALL\n"
            '  COMMAND ${CMAKE_COMMAND} -E touch "${CMAKE_SOURCE_DIR}/started"\n'
            "  COMMAND ${CMAKE_COMMAND} -E sleep 30)\n"
            "enable_testing()\n"
            "add_test(NAME quick COMMAND ${CMAKE_COMMAND} -E echo ok)\n"
        )
        self.interrupt(project, marker)

    def test_external_configuration_interruption(self):
        project = self.root / "configure"
        project.mkdir()
        marker = project / "started"
        (project / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.20)\n"
            "project(cancel_configure LANGUAGES CXX)\n"
            'file(WRITE "${CMAKE_SOURCE_DIR}/started" "started")\n'
            "execute_process(COMMAND ${CMAKE_COMMAND} -E sleep 30)\n"
            "enable_testing()\n"
            "add_test(NAME quick COMMAND ${CMAKE_COMMAND} -E echo ok)\n"
        )
        self.interrupt(project, marker)

    def test_ctest_interruption(self):
        project = self.root / "ctest"
        project.mkdir()
        marker = project / "started"
        (project / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.20)\n"
            "project(cancel_test LANGUAGES CXX)\n"
            "enable_testing()\n"
            "add_test(NAME slow COMMAND ${CMAKE_COMMAND} -E env\n"
            '  TEST_MARKER=${CMAKE_SOURCE_DIR}/started sh -c "touch $TEST_MARKER; sleep 30")\n'
        )
        self.interrupt(project, marker)

    def test_standalone_compiler_interruption(self):
        source = self.root / "main.cpp"
        source.write_text("int main() { return 0; }\n")
        marker = self.root / "compiler.pid"
        compiler = self.root / "slow-cxx"
        compiler.write_text(
            "#!/bin/sh\n"
            f"printf '%s' \"$$\" > '{marker}'\n"
            "sleep 30\n"
            "exec /usr/bin/c++ \"$@\"\n"
        )
        compiler.chmod(0o755)
        env = dict(self.env, CXX=str(compiler))
        process = subprocess.Popen(
            [VIX, "run", str(source), "--diagnostics=off"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=env,
            start_new_session=True,
        )
        try:
            deadline = time.monotonic() + 20
            while not marker.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertTrue(marker.exists(), "compiler did not start")
            compiler_pid = int(marker.read_text())
            os.killpg(process.pid, signal.SIGINT)
            stdout, stderr = process.communicate(timeout=10)
            self.assertEqual(process.returncode, 130, (stdout, stderr))
            cache = self.root / "home" / ".vix" / "cache" / "scripts"
            self.assertFalse(list(cache.rglob("binary.*.pending")))
            with self.assertRaises(ProcessLookupError):
                os.kill(compiler_pid, 0)
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
                process.communicate(timeout=5)

    def test_direct_source_application_interruption(self):
        source = self.root / "runtime.cpp"
        marker = self.root / "application.pid"
        source.write_text(
            "#include <fstream>\n#include <unistd.h>\n"
            f'int main() {{ std::ofstream("{marker}") << getpid(); sleep(30); }}\n'
        )
        process = subprocess.Popen(
            [VIX, str(source), "--diagnostics=off"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            env=self.env,
            start_new_session=True,
        )
        try:
            deadline = time.monotonic() + 20
            while not marker.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertTrue(marker.exists(), "application did not start")
            application_pid = int(marker.read_text())
            os.killpg(process.pid, signal.SIGINT)
            stdout, stderr = process.communicate(timeout=10)
            self.assertEqual(process.returncode, 130, (stdout, stderr))
            with self.assertRaises(ProcessLookupError):
                os.kill(application_pid, 0)
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
                process.communicate(timeout=5)


if __name__ == "__main__":
    unittest.main(verbosity=2)
