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

    def native_engine_compiler_interruption(self, argv, label):
        project = self.root / ("native-" + label)
        project.mkdir()
        (project / "vix.toml").write_text(
            'format = 1\n[project]\nname = "cancel-native"\n'
            '[[targets]]\nname = "app"\nkind = "executable"\n'
            'sources = ["main.cpp"]\n'
            '[[tests]]\nname = "native-smoke"\ntarget = "app"\n'
        )
        (project / "main.cpp").write_text('int main() { return 0; }\n')
        marker = self.root / ("native-compiler-" + label + ".pid")
        compiler = self.root / ("slow-native-cxx-" + label)
        compiler.write_text(
            "#!/bin/sh\n"
            "for argument do\n"
            "  if [ \"$argument\" = -c ]; then\n"
            f"    printf '%s' \"$$\" > '{marker}'\n"
            "    sleep 30\n"
            "    break\n"
            "  fi\n"
            "done\n"
            "exec /usr/bin/g++ \"$@\"\n"
        )
        compiler.chmod(0o755)
        env = dict(self.env, VIX_NATIVE_ENGINE_PLANNER="1", CXX=str(compiler))
        process = subprocess.Popen(
            [VIX, *argv], cwd=project,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=env, start_new_session=True,
        )
        try:
            deadline = time.monotonic() + 20
            while not marker.exists() and process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertTrue(marker.exists(), "native compiler did not start")
            compiler_pid = int(marker.read_text())
            os.killpg(process.pid, signal.SIGINT)
            stdout, stderr = process.communicate(timeout=10)
            self.assertEqual(process.returncode, 130, (stdout, stderr))
            self.assertIn(b"Cancelled", stderr)
            self.assertNotIn(b"error[B0000]", stderr)
            backend = project / ".vix" / "build"
            self.assertFalse(list(backend.rglob("*.vix-tmp-*")),
                             "cancelled native build retained temporary outputs")
            self.assertFalse(list(backend.glob("*/backend/app")),
                             "cancelled native build published an executable")
            with self.assertRaises(ProcessLookupError):
                os.kill(compiler_pid, 0)
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
                process.communicate(timeout=5)

    def test_native_engine_build_compiler_interruption(self):
        self.native_engine_compiler_interruption(["build", "app"], "build")

    def test_native_engine_run_compiler_interruption(self):
        self.native_engine_compiler_interruption(["run", "app"], "run")

    def test_native_engine_test_compiler_interruption(self):
        self.native_engine_compiler_interruption(["test"], "test")

    def test_native_engine_dev_compiler_interruption(self):
        self.native_engine_compiler_interruption(["dev", "--diagnostics=off"], "dev")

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
            self.assertIn(b"Cancelled running program", stderr)
            self.assertNotIn(b"Program interrupted by user", stdout + stderr)
            with self.assertRaises(ProcessLookupError):
                os.kill(application_pid, 0)
        finally:
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
                process.communicate(timeout=5)

    def test_application_exit_130_is_not_user_cancellation(self):
        source = self.root / "exit130.cpp"
        source.write_text(
            '#include <cstdio>\nint main() { std::fputs("interrupted by user\\n", stderr); return 130; }\n'
        )
        result = subprocess.run(
            [VIX, str(source), "--diagnostics=off"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=self.env, timeout=20, check=False,
        )
        self.assertEqual(result.returncode, 130, (result.stdout, result.stderr))
        self.assertIn(b"interrupted by user", result.stderr)
        self.assertIn(b"program exited with status 130", result.stderr)
        self.assertNotIn(b"Cancelled", result.stdout + result.stderr)

    def test_native_application_exit_130_is_not_build_cancellation(self):
        project = self.root / "native-exit130"
        project.mkdir()
        (project / "vix.toml").write_text(
            'format = 1\n[project]\nname = "native-exit130"\n'
            '[[targets]]\nname = "app"\nkind = "executable"\n'
            'sources = ["main.cpp"]\n'
        )
        (project / "main.cpp").write_text(
            '#include <cstdio>\nint main() { std::fputs("APP_130\\n", stderr); return 130; }\n'
        )
        result = subprocess.run(
            [VIX, "run", "app", "--diagnostics=off"], cwd=project,
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=dict(self.env, VIX_NATIVE_ENGINE_PLANNER="1"),
            timeout=30, check=False,
        )
        self.assertEqual(result.returncode, 130, (result.stdout, result.stderr))
        self.assertIn(b"APP_130", result.stderr)
        self.assertNotIn(b"Cancelled", result.stdout + result.stderr)

    def test_native_test_exit_130_is_a_failed_test(self):
        project = self.root / "native-test-exit130"
        project.mkdir()
        (project / "vix.toml").write_text(
            'format=1\n[project]\nname="native-test-exit130"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
            '[[tests]]\nname="exit130"\ntarget="app"\n'
        )
        (project / "main.cpp").write_text('int main() { return 130; }\n')
        for private in (False, True):
            environment = dict(self.env)
            if private:
                environment["VIX_NATIVE_ENGINE_PLANNER"] = "1"
            result = subprocess.run([VIX, "test", "--diagnostics=off"], cwd=project,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=environment,
                timeout=30, check=False)
            self.assertEqual(result.returncode, 1, (private, result.stdout, result.stderr))
            self.assertIn(b"exit130 ... FAILED (exit 130)", result.stdout)
            self.assertNotIn(b"Cancelled", result.stdout + result.stderr)

    def test_native_test_execution_interruption(self):
        project = self.root / "native-test-interruption"
        project.mkdir()
        (project / "vix.toml").write_text(
            'format=1\n[project]\nname="native-test-interruption"\n'
            '[[targets]]\nname="app"\nkind="executable"\nsources=["main.cpp"]\n'
            '[[tests]]\nname="slow"\ntarget="app"\n'
        )
        (project / "main.cpp").write_text(
            '#include <fstream>\n#include <unistd.h>\n'
            'int main() { std::ofstream("test.pid") << getpid(); sleep(30); }\n'
        )
        for private in (False, True):
            (project / "test.pid").unlink(missing_ok=True)
            environment = dict(self.env)
            if private:
                environment["VIX_NATIVE_ENGINE_PLANNER"] = "1"
            process = subprocess.Popen([VIX, "test", "--diagnostics=off"], cwd=project,
                stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=environment,
                start_new_session=True)
            try:
                marker = project / "test.pid"
                deadline = time.monotonic() + 20
                while not marker.exists() and process.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.05)
                self.assertTrue(marker.exists(), (private, process.poll()))
                child_pid = int(marker.read_text())
                os.killpg(process.pid, signal.SIGINT)
                out, err = process.communicate(timeout=10)
                self.assertEqual(process.returncode, 130, (private, out, err))
                self.assertIn(b"Cancelled", out + err)
                with self.assertRaises(ProcessLookupError):
                    os.kill(child_pid, 0)
            finally:
                if process.poll() is None:
                    os.killpg(process.pid, signal.SIGKILL)
                    process.communicate(timeout=5)

    def test_exited_application_does_not_wait_for_descendant_output_pipe(self):
        source = self.root / "descendant.cpp"
        source.write_text(
            "#include <fstream>\n#include <unistd.h>\n"
            'int main() { auto child = fork(); if (child == 0) { '
            'std::ofstream("descendant.pid") << getpid(); sleep(8); _exit(0); } '
            'std::ofstream("primary.started") << "ready"; return 0; }\n'
        )
        process = subprocess.Popen(
            [VIX, "run", "descendant.cpp", "--diagnostics=off"],
            cwd=self.root, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=self.env, start_new_session=True,
        )
        descendant_pid = None
        try:
            marker = self.root / "primary.started"
            pid_file = self.root / "descendant.pid"
            deadline = time.monotonic() + 20
            while (not marker.exists() or not pid_file.exists()) and \
                    process.poll() is None and time.monotonic() < deadline:
                time.sleep(0.05)
            self.assertTrue(marker.exists() and pid_file.exists(),
                            "primary and descendant did not start")
            descendant_pid = int(pid_file.read_text())
            self.assertEqual(process.wait(timeout=3), 0,
                             "Vix waited for a descendant's inherited output pipe")
        finally:
            if descendant_pid is not None:
                try:
                    os.kill(descendant_pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            if process.poll() is None:
                os.killpg(process.pid, signal.SIGKILL)
            process.communicate(timeout=5)


if __name__ == "__main__":
    unittest.main(verbosity=2)
