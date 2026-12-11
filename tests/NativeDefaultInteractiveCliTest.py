#!/usr/bin/env python3
"""Qualify the default Linux native backend with a controlling terminal."""

import os
import hashlib
from pathlib import Path
import pty
import select
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest


VIX = str(Path(sys.argv[1]).resolve())
del sys.argv[1]


class NativeDefaultInteractive(unittest.TestCase):
    def test_default_build_and_interactive_run(self):
        with tempfile.TemporaryDirectory(prefix="vix-native-default-pty-") as temporary:
            root = Path(temporary)
            project = root / "project"
            project.mkdir()
            (project / "vix.toml").write_text(
                'format = 1\n[project]\nname = "interactive"\n'
                '[[targets]]\nname = "app"\nkind = "executable"\n'
                'sources = ["main.cpp"]\n'
            )
            (project / "main.cpp").write_text(
                '#include <cstdio>\n#include <cstring>\n#include <unistd.h>\n'
                'int main() {\n'
                '  std::printf("TTY=%d,%d,%d\\n", isatty(0), isatty(1), isatty(2));\n'
                '  std::fflush(stdout);\n'
                '  char line[80]; if (!std::fgets(line, sizeof(line), stdin)) return 3;\n'
                '  if (std::strcmp(line, "WAIT\\n") == 0) {\n'
                '    std::puts("WAITING"); std::fflush(stdout); pause(); return 4;\n'
                '  }\n'
                '  std::printf("INPUT=%s", line); return 0;\n'
                '}\n'
            )
            tools = root / "tools"
            tools.mkdir()
            for name in ("as", "ld"):
                source = shutil.which(name)
                self.assertIsNotNone(source)
                (tools / name).symlink_to(source)
            environment = dict(os.environ, CXX=shutil.which("g++"),
                               AR=shutil.which("ar"), PATH=str(tools), NO_COLOR="1")
            environment.pop("VIX_NATIVE_ENGINE_PLANNER", None)
            built = subprocess.run([VIX, "build", "app"], cwd=project,
                                   env=environment, capture_output=True, timeout=30)
            self.assertEqual(built.returncode, 0, (built.stdout, built.stderr))
            self.assertFalse(list((project / ".vix" / "build").rglob("CMakeCache.txt")))
            unexpected_override = subprocess.run(
                [VIX, "build", "app"], cwd=project,
                env=dict(environment, VIX_NATIVE_ENGINE_PLANNER=""),
                capture_output=True, timeout=15)
            self.assertEqual(unexpected_override.returncode, 0,
                             (unexpected_override.stdout, unexpected_override.stderr))
            self.assertFalse(list((project / ".vix" / "build").rglob("CMakeCache.txt")))
            cleaned = subprocess.run([VIX, "build", "app", "--clean"], cwd=project,
                                     env=environment, capture_output=True, timeout=30)
            self.assertEqual(cleaned.returncode, 0, (cleaned.stdout, cleaned.stderr))
            self.assertFalse(list((project / ".vix" / "build").glob("*/source")),
                             "Engine clean recreated an unused generated-CMake source directory")
            artifacts = [path for path in (project / ".vix" / "build").rglob("app")
                         if path.is_file() and os.access(path, os.X_OK)]
            self.assertEqual(len(artifacts), 1, artifacts)
            prior = hashlib.sha256(artifacts[0].read_bytes()).hexdigest()
            for name, value in (("CXXFLAGS", "-D_GLIBCXX_USE_CXX11_ABI=0"),
                                ("CPPFLAGS", "-Iuntracked")):
                changed = subprocess.run([VIX, "build", "app"], cwd=project,
                                         env=dict(environment, **{name: value}),
                                         capture_output=True, timeout=15)
                self.assertEqual(changed.returncode, 2, (changed.stdout, changed.stderr))
                self.assertIn(name.encode() + b" is not supported", changed.stderr)
                self.assertEqual(hashlib.sha256(artifacts[0].read_bytes()).hexdigest(), prior)
            missing_compiler = root / "missing-compiler"
            rejected = subprocess.run([VIX, "build", "app"], cwd=project,
                                      env=dict(environment, CXX=str(missing_compiler)),
                                      capture_output=True, timeout=15)
            self.assertEqual(rejected.returncode, 2, (rejected.stdout, rejected.stderr))
            self.assertIn(str(missing_compiler).encode() + b" was not found", rejected.stderr)
            self.assertEqual(hashlib.sha256(artifacts[0].read_bytes()).hexdigest(), prior)
            piped = subprocess.run([VIX, "run", "app", "--diagnostics=off"],
                                   cwd=project, env=environment, input=b"pipe\n",
                                   capture_output=True, timeout=15)
            self.assertEqual(piped.returncode, 0, (piped.stdout, piped.stderr))
            self.assertIn(b"TTY=0,0,0", piped.stdout)
            self.assertIn(b"INPUT=pipe", piped.stdout)

            def interactive(arguments, line, interrupt):
                pid, fd = pty.fork()
                if pid == 0:
                    os.chdir(project)
                    os.execve(VIX, [VIX, *arguments], environment)
                output = b""
                sent = False
                interrupted = False
                status = None
                try:
                    deadline = time.monotonic() + 15
                    while time.monotonic() < deadline:
                        ready, _, _ = select.select([fd], [], [], 0.05)
                        if ready:
                            try:
                                output += os.read(fd, 4096)
                            except OSError:
                                pass
                        if b"TTY=1,1,1" in output and not sent:
                            os.write(fd, line)
                            sent = True
                        if interrupt and b"WAITING" in output and not interrupted:
                            os.write(fd, b"\x03")
                            interrupted = True
                        done, raw = os.waitpid(pid, os.WNOHANG)
                        if done:
                            status = os.waitstatus_to_exitcode(raw)
                            break
                    self.assertIsNotNone(status, output)
                    return status, output
                finally:
                    if status is None:
                        os.killpg(pid, signal.SIGKILL)
                        os.waitpid(pid, 0)
                    os.close(fd)

            status, output = interactive(["run", "app", "--diagnostics=off"],
                                         b"hello\n", False)
            self.assertEqual(status, 0, output)
            self.assertIn(b"INPUT=hello", output)
            status, output = interactive(["run", "app", "--diagnostics=off"],
                                         b"WAIT\n", True)
            self.assertEqual(status, 130, output)
            self.assertIn(b"Cancelled", output)
            status, output = interactive(["dev", "app", "--diagnostics=off"],
                                         b"WAIT\n", True)
            self.assertIn(status, (0, 130), output)
            self.assertIn(b"TTY=1,1,1", output)
            self.assertIn(b"WAITING", output)


if __name__ == "__main__":
    unittest.main()
