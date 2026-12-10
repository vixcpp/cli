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

    def test_header_change_during_compile_preserves_previous_artifact(self):
        with tempfile.TemporaryDirectory(prefix="vix-native-header-edit-") as temporary:
            root = Path(temporary)
            project = root / "project"
            project.mkdir()
            (root / "home").mkdir()
            (project / "vix.toml").write_text(
                'format = 1\n[project]\nname = "header-edit"\n'
                '[[targets]]\nname = "app"\nkind = "executable"\n'
                'sources = ["main.cpp"]\n'
            )
            source = project / "main.cpp"
            source.write_text(
                '#include "value.hpp"\n#include <cstdio>\n'
                'int main() { std::puts(VALUE); }\n'
            )
            header = project / "value.hpp"
            header.write_text('#define VALUE "HEADER_OLD"\n')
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

            source.write_text(source.read_text() + "\n// force recompilation\n")
            original_mtime = header.stat().st_mtime_ns
            trigger.touch()
            rebuilding = subprocess.Popen(argv, cwd=project, env=environment,
                                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                deadline = time.monotonic() + 20
                while not marker.exists() and rebuilding.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(marker.exists(), "compiler did not finish before header edit")
                header.write_text('#define VALUE "HEADER_FINAL"\n')
                os.utime(header, ns=(original_mtime, original_mtime))
                stdout, stderr = rebuilding.communicate(timeout=30)
                self.assertNotEqual(rebuilding.returncode, 0, (stdout, stderr))
                self.assertIn(b"dependency changed during compilation", stderr)
                self.assertEqual(hashlib.sha256(artifact.read_bytes()).hexdigest(), prior,
                                 "a concurrent header edit replaced the prior executable")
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
                             (0, b"HEADER_FINAL\n"), executed.stderr)

            fresh = root / "first-build"
            fresh.mkdir()
            (fresh / "vix.toml").write_text((project / "vix.toml").read_text())
            (fresh / "main.cpp").write_text(source.read_text())
            fresh_header = fresh / "value.hpp"
            fresh_header.write_text('#define VALUE "FIRST_OLD"\n')
            marker.unlink()
            trigger.touch()
            first_build = subprocess.Popen(argv, cwd=fresh, env=environment,
                                           stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                deadline = time.monotonic() + 20
                while not marker.exists() and first_build.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(marker.exists(), "first compiler did not finish before header edit")
                fresh_header.write_text('#define VALUE "FIRST_FINAL"\n')
                stdout, stderr = first_build.communicate(timeout=30)
                self.assertNotEqual(first_build.returncode, 0, (stdout, stderr))
                self.assertIn(b"dependency changed during compilation", stderr)
                self.assertFalse(list((fresh / ".vix" / "build").glob("*/backend/app")))
            finally:
                if first_build.poll() is None:
                    first_build.kill()
                    first_build.communicate(timeout=5)
            trigger.unlink()
            retried = subprocess.run(argv, cwd=fresh, env=environment,
                                     capture_output=True, timeout=30, check=False)
            self.assertEqual(retried.returncode, 0, (retried.stdout, retried.stderr))
            fresh_artifact = next((fresh / ".vix" / "build").glob("*/backend/app"))
            fresh_run = subprocess.run([fresh_artifact], cwd=fresh, capture_output=True,
                                       timeout=10, check=False)
            self.assertEqual((fresh_run.returncode, fresh_run.stdout),
                             (0, b"FIRST_FINAL\n"), fresh_run.stderr)

    def test_new_include_candidate_during_compile_preserves_previous_artifact(self):
        with tempfile.TemporaryDirectory(prefix="vix-native-include-edit-") as temporary:
            root = Path(temporary)
            project = root / "project"
            project.mkdir()
            (root / "home").mkdir()
            high = project / "inc_high"
            low = project / "inc_low"
            high.mkdir()
            low.mkdir()
            (project / "vix.toml").write_text(
                'format = 1\n[project]\nname = "include-edit"\n'
                '[[targets]]\nname = "app"\nkind = "executable"\n'
                'sources = ["main.cpp"]\n'
                '[targets.includes]\nprivate = ["inc_high", "inc_low"]\n'
            )
            source = project / "main.cpp"
            source.write_text(
                '#include <choice.hpp>\n#include <cstdio>\n'
                'int main() { std::puts(CHOICE); }\n'
            )
            (low / "choice.hpp").write_text('#define CHOICE "LOW"\n')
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

            source.write_text(source.read_text() + "\n// force recompilation\n")
            trigger.touch()
            rebuilding = subprocess.Popen(argv, cwd=project, env=environment,
                                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                deadline = time.monotonic() + 20
                while not marker.exists() and rebuilding.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(marker.exists(), "compiler did not finish before new candidate")
                (high / "choice.hpp").write_text('#define CHOICE "HIGH"\n')
                stdout, stderr = rebuilding.communicate(timeout=30)
                self.assertNotEqual(rebuilding.returncode, 0, (stdout, stderr))
                self.assertIn(b"include search path changed during compilation", stderr)
                self.assertEqual(hashlib.sha256(artifact.read_bytes()).hexdigest(), prior,
                                 "a new include candidate replaced the prior executable")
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
                             (0, b"HIGH\n"), executed.stderr)

    def test_nested_include_candidate_invalidates_warm_and_dirty_build(self):
        with tempfile.TemporaryDirectory(prefix="vix-native-nested-include-") as temporary:
            root = Path(temporary)
            project = root / "project"
            project.mkdir()
            (root / "home").mkdir()
            high = project / "inc_high"
            low = project / "inc_low"
            (high / "sub").mkdir(parents=True)
            (low / "sub").mkdir(parents=True)
            (project / "vix.toml").write_text(
                'format=1\n[project]\nname="nested-include"\n'
                '[[targets]]\nname="app"\nkind="executable"\n'
                'sources=["main.cpp"]\n[targets.includes]\n'
                'private=["inc_high", "inc_low"]\n'
            )
            source = project / "main.cpp"
            source.write_text(
                '#include <sub/choice.hpp>\n#include <cstdio>\n'
                'int main() { std::puts(CHOICE); }\n'
            )
            (low / "sub/choice.hpp").write_text('#define CHOICE "LOW"\n')
            candidate = high / "sub/choice.hpp"
            marker = root / "compiler-finished"
            trigger = root / "delay-compiler-exit"
            wrapper = root / "pause-after-compile"
            wrapper.write_text(
                '#!/bin/sh\nfor argument do\n'
                '  if [ "$argument" = -c ]; then\n'
                '    /usr/bin/g++ "$@" || exit $?\n'
                f'    if [ -f "{trigger}" ]; then\n'
                f'      touch "{marker}"\n'
                '      sleep 2\n'
                '    fi\n'
                '    exit 0\n'
                '  fi\n'
                'done\nexec /usr/bin/g++ "$@"\n'
            )
            wrapper.chmod(0o755)
            environment = dict(os.environ, HOME=str(root / "home"),
                               VIX_NATIVE_ENGINE_PLANNER="1", CXX=str(wrapper),
                               NO_COLOR="1", CCACHE_DISABLE="1")
            argv = [VIX, "build", "app"]

            def build():
                return subprocess.run(argv, cwd=project, env=environment,
                                      capture_output=True, timeout=30)

            def output(artifact):
                result = subprocess.run([artifact], cwd=project,
                                        capture_output=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stderr)
                return result.stdout

            initial = build()
            self.assertEqual(initial.returncode, 0, (initial.stdout, initial.stderr))
            artifact = next((project / ".vix/build").glob("*/backend/app"))
            self.assertEqual(output(artifact), b"LOW\n")
            root_mtime = high.stat().st_mtime_ns
            candidate.write_text('#define CHOICE "HIGH"\n')
            self.assertEqual(high.stat().st_mtime_ns, root_mtime)
            changed = build()
            self.assertEqual(changed.returncode, 0, (changed.stdout, changed.stderr))
            self.assertIn(b"Compiling app", changed.stdout)
            self.assertEqual(output(artifact), b"HIGH\n")

            candidate.unlink()
            reverted = build()
            self.assertEqual(reverted.returncode, 0, (reverted.stdout, reverted.stderr))
            self.assertEqual(output(artifact), b"LOW\n")
            prior = hashlib.sha256(artifact.read_bytes()).hexdigest()
            source.write_text(source.read_text() + "\n// force recompilation\n")
            marker.unlink(missing_ok=True)
            trigger.touch()
            rebuilding = subprocess.Popen(argv, cwd=project, env=environment,
                                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                deadline = time.monotonic() + 20
                while not marker.exists() and rebuilding.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(marker.exists(), "compiler did not finish before nested candidate")
                candidate.write_text('#define CHOICE "HIGH"\n')
                self.assertEqual(high.stat().st_mtime_ns, root_mtime)
                stdout, stderr = rebuilding.communicate(timeout=30)
                self.assertNotEqual(rebuilding.returncode, 0, (stdout, stderr))
                self.assertIn(b"include search path changed during compilation", stderr)
                self.assertEqual(hashlib.sha256(artifact.read_bytes()).hexdigest(), prior)
                self.assertFalse(list((project / ".vix/build").rglob("*.vix-tmp-*")))
            finally:
                if rebuilding.poll() is None:
                    rebuilding.kill()
                    rebuilding.communicate(timeout=5)
            trigger.unlink()
            final = build()
            self.assertEqual(final.returncode, 0, (final.stdout, final.stderr))
            self.assertEqual(output(artifact), b"HIGH\n")

            fresh = root / "first-build"
            fresh.mkdir()
            (fresh / "vix.toml").write_text((project / "vix.toml").read_text())
            (fresh / "main.cpp").write_text(source.read_text())
            (fresh / "inc_high/sub").mkdir(parents=True)
            (fresh / "inc_low/sub").mkdir(parents=True)
            (fresh / "inc_low/sub/choice.hpp").write_text('#define CHOICE "LOW"\n')
            fresh_candidate = fresh / "inc_high/sub/choice.hpp"
            marker.unlink(missing_ok=True)
            trigger.touch()
            first = subprocess.Popen(argv, cwd=fresh, env=environment,
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            try:
                deadline = time.monotonic() + 20
                while not marker.exists() and first.poll() is None and time.monotonic() < deadline:
                    time.sleep(0.02)
                self.assertTrue(marker.exists(), "first compiler did not finish before nested candidate")
                fresh_candidate.write_text('#define CHOICE "HIGH"\n')
                stdout, stderr = first.communicate(timeout=30)
                self.assertNotEqual(first.returncode, 0, (stdout, stderr))
                self.assertIn(b"include search path changed during compilation", stderr)
                self.assertFalse(list((fresh / ".vix/build").rglob("backend/app")))
            finally:
                if first.poll() is None:
                    first.kill()
                    first.communicate(timeout=5)
            trigger.unlink()
            retried = subprocess.run(argv, cwd=fresh, env=environment,
                                     capture_output=True, timeout=30)
            self.assertEqual(retried.returncode, 0, (retried.stdout, retried.stderr))
            fresh_artifact = next((fresh / ".vix/build").glob("*/backend/app"))
            self.assertEqual(output(fresh_artifact), b"HIGH\n")


if __name__ == "__main__":
    unittest.main()
