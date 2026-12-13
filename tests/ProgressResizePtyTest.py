#!/usr/bin/env python3
"""Exercise live activity redraws across repeated PTY width and height changes."""

import errno
import fcntl
import os
import pty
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
    changes = [(0.65, 5, 14), (0.90, 6, 42), (1.15, 1, 10),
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


class ReflowScreen:
    """Model line reflow, cursor displacement and screen/scrollback migration."""

    def __init__(self, rows, columns):
        self.rows = rows
        self.columns = columns
        self.logical = ""
        self.screen = []
        self.scrollback = []
        self.cursor = (0, 0)
        self.peak_scrollback = 0

    def feed(self, data):
        assert b"\x1b" not in data, "activity output used cursor or terminal-mode controls"
        text = data.decode(errors="replace")
        assert "\r" not in text.replace("\r\n", ""), "unexpected carriage return"
        self.logical += text.replace("\r\n", "\n")
        self._layout()

    def resize(self, rows, columns):
        self.rows, self.columns = rows, columns
        self._layout()

    def _layout(self):
        physical = []
        for logical_line in self.logical.split("\n"):
            physical.extend(logical_line[index:index + self.columns]
                            for index in range(0, len(logical_line), self.columns))
            if not logical_line:
                physical.append("")
        self.scrollback = physical[:-self.rows]
        self.screen = physical[-self.rows:]
        self.cursor = (len(self.screen) - 1, len(self.screen[-1]))
        self.peak_scrollback = max(self.peak_scrollback, len(self.scrollback))


def main():
    output, marks = run(sys.argv[1])
    # A PTY alone does not reflow already displayed rows. Feed the same bytes
    # through a screen with width changes, cursor movement and scrollback.
    model = ReflowScreen(marks[0][1], marks[0][2])
    positions = []
    for index, (offset, rows, columns) in enumerate(marks):
        if index:
            model.resize(rows, columns)
            positions.append((model.cursor, len(model.scrollback)))
        end = marks[index + 1][0] if index + 1 < len(marks) else len(output)
        model.feed(output[offset:end])
    assert model.peak_scrollback > 0, "fixture did not exercise scrollback"
    assert len(set(positions)) > 1, "fixture did not displace the cursor"
    assert model.columns == 78 and model.rows == 12
    screen, _ = reconstruct(output)
    names = ("Compiling first-long-target-name ",
             "Compiling second-long-target-name ",
             "Linking third-long-target-name ")
    assert all(screen.count(name) == 1 for name in names), screen
    assert [screen.index(name) for name in names] == sorted(screen.index(name) for name in names), screen
    assert screen.endswith("APPLICATION_MARKER\n"), screen
    reflowed = "\n".join(model.scrollback + model.screen)
    assert all(reflowed.count(name) == 1 for name in names), reflowed
    assert reflowed.endswith("APPLICATION_MARKER\n"), reflowed


if __name__ == "__main__":
    main()
