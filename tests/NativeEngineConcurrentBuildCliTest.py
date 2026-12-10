"""Two private native planner processes must publish one coherent build."""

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


if __name__ == "__main__":
    unittest.main()
