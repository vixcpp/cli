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


if __name__ == "__main__":
    unittest.main(verbosity=2)
