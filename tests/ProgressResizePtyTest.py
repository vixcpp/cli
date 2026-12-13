#!/usr/bin/env python3
"""Exercise live activity redraws across repeated PTY width and height changes."""

import errno
import fcntl
import os
import pty
import re
import select
import signal
import struct
import subprocess
import sys
import termios
import time

sys.dont_write_bytecode = True
from ProgressHistoryPtyTest import reconstruct


def resize(fd, rows, columns):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))


def run(fixture):
    master, slave = pty.openpty()
    resize(slave, 8, 70)
    try:
        process = subprocess.Popen([fixture, "resize"], stdin=subprocess.DEVNULL,
                                   stdout=slave, stderr=slave,
                                   env=dict(os.environ, NO_COLOR="1"))
    finally:
        os.close(slave)
    changes = [(0.65, 5, 14), (0.90, 6, 42), (1.15, 4, 10),
               (1.40, 7, 68), (1.65, 5, 18), (1.95, 12, 78)]
    output = bytearray()
    marks = [(0, 8, 70)]
    started = time.monotonic()
    try:
        while True:
            elapsed = time.monotonic() - started
            if elapsed > 8:
                process.kill()
                raise AssertionError("resizing fixture exceeded deadline")
            if changes and elapsed >= changes[0][0]:
                _, rows, columns = changes.pop(0)
                resize(master, rows, columns)
                os.kill(process.pid, signal.SIGWINCH)
                marks.append((len(output), rows, columns))
            ready, _, _ = select.select([master], [], [], 0.02)
            if not ready:
                continue
            try:
                data = os.read(master, 65536)
            except OSError as error:
                if error.errno == errno.EIO:
                    break
                raise
            if not data:
                break
            output.extend(data)
        assert process.wait(timeout=2) == 0
    finally:
        os.close(master)
    assert len(marks) == 7, marks
    return bytes(output), marks


def main():
    output, marks = run(sys.argv[1])
    text = output.decode(errors="replace")
    # Each redraw is a bounded, non-wrapping terminal transaction. Without
    # this guard, shrinking a previously drawn row changes its physical row
    # count and the next cursor-up operation clears a different activity.
    draws = list(re.finditer(r"\x1b\[\?7l(.*?)\x1b\[\?7h", text, re.S))
    assert len(draws) >= 6, (len(draws), text)
    assert text.count("\x1b[?7l") == text.count("\x1b[?7h"), text
    for draw in draws:
        width = next(columns for offset, _, columns in reversed(marks)
                     if offset <= draw.start())
        for line in draw.group(1).split("\n"):
            assert len(line.rstrip("\r")) < width, (width, line)
    assert any("Compiling first-long-target-name" in draw.group(1) and
               "Compiling second-long-target-name" in draw.group(1)
               for draw in draws), "concurrent activities were not visible"

    screen, _ = reconstruct(output)
    names = ("Compiling first-long-target-name ",
             "Compiling second-long-target-name ",
             "Linking third-long-target-name ")
    assert all(screen.count(name) == 1 for name in names), screen
    assert [screen.index(name) for name in names] == sorted(screen.index(name) for name in names), screen
    assert screen.endswith("APPLICATION_MARKER\n"), screen
    after_program = output[output.index(b"APPLICATION_MARKER"):]
    assert b"\x1b" not in after_program, after_program


if __name__ == "__main__":
    main()
