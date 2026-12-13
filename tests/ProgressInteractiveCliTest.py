#!/usr/bin/env python3
"""A real PTY receives bounded activity and releases it before application output."""
import argparse
import fcntl
import os
from pathlib import Path
import pty
import select
import shutil
import struct
import subprocess
import sys
import tempfile
import termios
import time

sys.dont_write_bytecode = True
from ProgressHistoryPtyTest import TerminalModel


def terminal_run(cli, root, env, command, resize=False):
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 30, 0, 0))
    try:
        process = subprocess.Popen([str(cli), *command], cwd=root, env=env,
                                   stdin=subprocess.DEVNULL, stdout=slave, stderr=slave)
    finally:
        os.close(slave)
    output = bytearray()
    deadline = time.monotonic() + 25
    resized = False
    try:
        while time.monotonic() < deadline:
            if resize and not resized and time.monotonic() > deadline - 24.5:
                fcntl.ioctl(master, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 90, 0, 0))
                resized = True
            readable, _, _ = select.select([master], [], [], 0.2)
            if readable:
                try:
                    chunk = os.read(master, 65536)
                except OSError:
                    break
                if not chunk:
                    break
                output.extend(chunk)
            if process.poll() is not None and not readable:
                break
        else:
            process.kill()
            raise AssertionError("PTY run exceeded its bounded deadline")
        assert process.wait(timeout=2) == 0, output.decode(errors="replace")
    finally:
        os.close(master)
    return bytes(output)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    args = parser.parse_args()
    compiler = shutil.which("g++")
    assert compiler
    with tempfile.TemporaryDirectory(prefix="vix-progress-pty-") as temp:
        root = Path(temp)
        (root / "main.cpp").write_text('#include <cstdio>\nint main(){puts("PROGRAM_MARKER");}\n')
        wrapper = root / "slow-compiler"
        wrapper.write_text(
            "#!/bin/sh\n"
            f'if [ "$1" = "--version" ]; then exec "{compiler}" "$@"; fi\n'
            "sleep 1\n"
            f'exec "{compiler}" "$@"\n'
        )
        wrapper.chmod(0o755)
        env = dict(os.environ, CXX=str(wrapper), TERM="xterm", NO_COLOR="1")
        first = terminal_run(args.cli, root, env, ["run", "main.cpp"], resize=True)
        model = TerminalModel(24, 30)
        model.feed(first)
        assert not model.pending
        assert b"\x1b[?1049" not in first and b"\x1b[2J" not in first, first
        assert "Compiling main" in model.main, model.main
        assert "PROGRAM_MARKER" in model.main, model.main
        assert b"% of tasks" not in first and b"tasks (" not in first
        tail = first[first.index(b"PROGRAM_MARKER"):]
        assert b"\x1b" not in tail, tail
        warm = terminal_run(args.cli, root, env, ["run", "main.cpp"])
        assert b"PROGRAM_MARKER" in warm and b"% of tasks" not in warm
        assert b"Building" not in warm and b"Compiling" not in warm, warm
        redirected = subprocess.run([str(args.cli), "run", "main.cpp"], cwd=root,
                                    env=env, capture_output=True, timeout=15)
        assert redirected.returncode == 0, redirected.stderr
        assert b"\x1b" not in redirected.stdout + redirected.stderr
        assert b"PROGRAM_MARKER" in redirected.stdout
        quiet = subprocess.run([str(args.cli), "run", "main.cpp", "--quiet"], cwd=root,
                               env=env, capture_output=True, timeout=15)
        assert quiet.returncode == 0 and b"PROGRAM_MARKER" in quiet.stdout
        assert b"Compiling" not in quiet.stdout + quiet.stderr


if __name__ == "__main__":
    main()
