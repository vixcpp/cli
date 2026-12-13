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
from ProgressHistoryPtyTest import TerminalModel


def resize(fd, rows, columns):
    fcntl.ioctl(fd, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))


def run(fixture):
    master, slave = pty.openpty()
    resize(slave, 8, 70)
    try:
        process = subprocess.Popen([fixture, "resize"], stdin=subprocess.DEVNULL,
                                   stdout=slave, stderr=slave,
                                   env=dict(os.environ, TERM="xterm", NO_COLOR="1"))
    finally:
        os.close(slave)
    changes = [(0.65, 5, 14), (0.90, 6, 42), (1.15, 1, 10),
               (1.60, 7, 68), (1.85, 5, 18), (2.10, 12, 78)]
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
    # A PTY alone does not reflow already displayed rows. Feed the same bytes
    # through a screen with width changes, cursor movement and scrollback.
    model = TerminalModel(marks[0][1], marks[0][2])
    for index, (offset, rows, columns) in enumerate(marks):
        if index:
            model.resize(rows, columns)
        end = marks[index + 1][0] if index + 1 < len(marks) else len(output)
        model.feed(output[offset:end])
    assert not model.pending and not model.in_alternate
    assert model.peak_scrollback > 0, "fixture did not exercise scrollback"
    assert model.columns == 78 and model.rows == 12
    assert model.frames, "no live frames were rendered"
    assert len({generation for generation, _, _, _ in model.frames}) >= 3, model.frames
    assert any(generation == 6 for generation, _, _, _ in model.frames), model.frames
    narrow = [frame for _, frame, _, columns in model.frames if columns == 10]
    assert narrow and all(re.search(r"[0-9.]+s", frame) for frame in narrow), narrow
    # Both timers must be visible and independently advance before completion.
    concurrent = [frame for _, frame, _, _ in model.frames
                  if "Compiling first-long-target-name" in frame and
                  "Compiling second-long-target-name" in frame]
    assert len(concurrent) >= 2, concurrent
    assert len({frame.split("Compiling first-long-target-name ", 1)[1].split("s", 1)[0]
                for frame in concurrent}) > 1, concurrent
    timers = []
    for frame in concurrent:
        first = re.search(r"Compiling first-long-target-name ([0-9.]+)s", frame)
        second = re.search(r"Compiling second-long-target-name ([0-9.]+)s", frame)
        if first and second:
            timers.append((float(first.group(1)), float(second.group(1))))
    assert any(left[0] < right[0] and left[1] == right[1]
               for left, right in zip(timers, timers[1:])), timers
    screen = model.main
    names = ("Compiling first-long-target-name ",
             "Compiling second-long-target-name ",
             "Linking third-long-target-name ")
    assert all(screen.count(name) == 1 for name in names), screen
    assert [screen.index(name) for name in names] == sorted(screen.index(name) for name in names), screen
    assert screen.endswith("APPLICATION_MARKER\n"), screen
    assert "PRIOR_OUTPUT_15\n" in screen and \
        "PRIOR_OUTPUT_15Compiling" not in screen, screen


if __name__ == "__main__":
    main()
