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
    # Wrap mode must stay disabled across the resizes. Restoring it after each
    # individual redraw lets terminals reflow earlier rows before Vix clears
    # them, even if those rows were originally written without wrapping.
    restore = text.index("\x1b[?7h")
    assert text.count("\x1b[?7h") == 1, text
    draws = []
    for marker in re.finditer(r"\x1b\[\?7l", text[:restore]):
        next_clear = text.find("\r\x1b[2K", marker.end())
        end = min(restore, next_clear if next_clear >= 0 else restore)
        draws.append((marker.start(), text[marker.end():end]))
    assert len(draws) >= 6, (len(draws), text)
    for marker_offset, content in draws:
        width = next(columns for mark_offset, _, columns in reversed(marks)
                     if mark_offset <= marker_offset)
        for line in content.split("\n"):
            assert len(line.rstrip("\r")) < width, (width, line)
    assert any("Compiling first-long-target-name" in content and
               "Compiling second-long-target-name" in content
               for _, content in draws), "concurrent activities were not visible"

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
