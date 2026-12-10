"""Two private native planner processes must publish one coherent build."""

import hashlib
import os
from pathlib import Path
import signal
import subprocess
import sys
import tempfile
import time
import unittest

VIX = str(Path(sys.argv.pop(1)).resolve())


@unittest.skipUnless(sys.platform.startswith("linux"), "native planner is Linux-only")
class ConcurrentNativeBuild(unittest.TestCase):
    def test_same_project_builds_are_serialized_through_publication(self):
        with tempfile.TemporaryDirectory(prefix="vix-native-concurrent-") as temporary:
            root = Path(temporary)
            project = root / "project with spaces"
            project.mkdir()
            (root / "home").mkdir()
            (project / "vix.toml").write_text(
                'format = 1\n[project]\nname = "concurrent"\n'
                '[[targets]]\nname = "app"\nkind = "executable"\n'
                'sources = ["main.cpp"]\n'
            )
            (project / "main.cpp").write_text(
                '#include <cstdio>\nint main() { std::puts("NATIVE_CONCURRENT_OK"); }\n'
            )
            marker = root / "compiler-entered"
            attempts = root / "compile-attempts"
            wrapper = root / "slow-cxx"
            wrapper.write_text(
                '#!/bin/sh\n'
                'for argument do\n'
                '  if [ "$argument" = -c ]; then\n'
                f'    printf x >> "{attempts}"\n'
                f'    touch "{marker}"\n'
                '    sleep 2\n'
                '    break\n'
                '  fi\n'
                'done\n'
                'exec /usr/bin/g++ "$@"\n'
            )
            wrapper.chmod(0o755)
            environment = dict(os.environ, HOME=str(root / "home"),
                               VIX_NATIVE_ENGINE_PLANNER="1", CXX=str(wrapper),
                               NO_COLOR="1", CCACHE_DISABLE="1")
            argv = [VIX, "build", "app"]
            first = subprocess.Popen(argv, cwd=project, env=environment,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            second = None
            waiting = None
            try:
                deadline = time.monotonic() + 20
                while not marker.exists() and first.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(marker.exists(), "first compilation did not start")
                second = subprocess.Popen(argv, cwd=project, env=environment,
                                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                time.sleep(0.1)
                self.assertIsNone(first.poll(), "first build ended before overlap")
                self.assertIsNone(second.poll(), "second build did not wait for publication")
                waiting = subprocess.Popen(argv, cwd=project, env=environment,
                                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                           start_new_session=True)
                time.sleep(0.1)
                self.assertIsNone(waiting.poll(), "third build did not reach the lock wait")
                os.killpg(waiting.pid, signal.SIGINT)
                waiting_out, waiting_err = waiting.communicate(timeout=5)
                self.assertEqual(waiting.returncode, 130, (waiting_out, waiting_err))
                self.assertIn(b"Cancelled", waiting_err)
                self.assertNotIn(b"error[B0000]", waiting_err)
                first_out, first_err = first.communicate(timeout=30)
                second_out, second_err = second.communicate(timeout=30)
                self.assertEqual(first.returncode, 0, (first_out, first_err))
                self.assertEqual(second.returncode, 0, (second_out, second_err))
                self.assertEqual(attempts.read_text(), "x",
                                 "concurrent processes compiled the same source")
                self.assertIn(b"Compiling app", first_out + first_err)
                self.assertIn(b"Up to date app", second_out + second_err)
                artifacts = list((project / ".vix" / "build").glob("*/backend/app"))
                self.assertEqual(len(artifacts), 1, artifacts)
                executed = subprocess.run([artifacts[0]], cwd=project,
                                          capture_output=True, timeout=10, check=False)
                self.assertEqual((executed.returncode, executed.stdout),
                                 (0, b"NATIVE_CONCURRENT_OK\n"), executed.stderr)
            finally:
                for child in (waiting, second, first):
                    if child is not None and child.poll() is None:
                        child.kill()
                        child.communicate(timeout=5)

    def test_source_change_during_compile_preserves_previous_artifact(self):
        with tempfile.TemporaryDirectory(prefix="vix-native-source-edit-") as temporary:
            root = Path(temporary)
            project = root / "project"
            project.mkdir()
            (root / "home").mkdir()
            (project / "vix.toml").write_text(
                'format = 1\n[project]\nname = "source-edit"\n'
                '[[targets]]\nname = "app"\nkind = "executable"\n'
                'sources = ["main.cpp"]\n'
            )
            source = project / "main.cpp"
            def program(value):
                return f'#include <cstdio>\nint main() {{ std::puts("{value}"); }}\n'
            source.write_text(program("SOURCE_OLD"))
            marker = root / "compiler-finished"
            trigger = root / "delay-compiler-exit"
            wrapper = root / "pause-after-compile"
            wrapper.write_text(
                '#!/bin/sh\n'
                'for argument do\n'
                '  if [ "$argument" = -c ]; then\n'
                '    /usr/bin/g++ "$@" || exit $?\n'
                f'    if [ -f "{trigger}" ]; then\n'
                f'      touch "{marker}"\n'
                '      sleep 2\n'
                '    fi\n'
                '    exit 0\n'
                '  fi\n'
                'done\n'
                'exec /usr/bin/g++ "$@"\n'
            )
            wrapper.chmod(0o755)
            environment = dict(os.environ, HOME=str(root / "home"),
                               VIX_NATIVE_ENGINE_PLANNER="1", CXX=str(wrapper),
                               NO_COLOR="1", CCACHE_DISABLE="1")
            argv = [VIX, "build", "app"]
            primed = subprocess.run(argv, cwd=project, env=environment,
                                    capture_output=True, timeout=30, check=False)
            self.assertEqual(primed.returncode, 0, (primed.stdout, primed.stderr))
            artifacts = list((project / ".vix" / "build").glob("*/backend/app"))
            self.assertEqual(len(artifacts), 1, artifacts)
            artifact = artifacts[0]
            prior = hashlib.sha256(artifact.read_bytes()).hexdigest()

            source.write_text(program("SOURCE_NEW"))
            trigger.touch()
            rebuilding = subprocess.Popen(argv, cwd=project, env=environment,
                                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                deadline = time.monotonic() + 20
                while not marker.exists() and rebuilding.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(marker.exists(), "compiler did not finish before source edit")
                source.write_text(program("SOURCE_FINAL"))
                stdout, stderr = rebuilding.communicate(timeout=30)
                self.assertNotEqual(rebuilding.returncode, 0, (stdout, stderr))
                self.assertIn(b"source changed during compilation", stderr)
                self.assertEqual(hashlib.sha256(artifact.read_bytes()).hexdigest(), prior,
                                 "a concurrent source edit replaced the prior executable")
                self.assertFalse(list((project / ".vix" / "build").rglob("*.vix-tmp-*")))
            finally:
                if rebuilding.poll() is None:
                    rebuilding.kill()
                    rebuilding.communicate(timeout=5)

            trigger.unlink()
            rebuilt = subprocess.run(argv, cwd=project, env=environment,
                                     capture_output=True, timeout=30, check=False)
            self.assertEqual(rebuilt.returncode, 0, (rebuilt.stdout, rebuilt.stderr))
            executed = subprocess.run([artifact], cwd=project, capture_output=True,
                                      timeout=10, check=False)
            self.assertEqual((executed.returncode, executed.stdout),
                             (0, b"SOURCE_FINAL\n"), executed.stderr)


if __name__ == "__main__":
    unittest.main()
