#!/usr/bin/env python3
"""Reconstruct inline PTY progress without permitting full-screen controls."""

import errno
import fcntl
import os
import pty
import re
import struct
import subprocess
import sys
import termios
import time


def run(fixture, mode=None, terminal=True):
    args = [fixture] + ([mode] if mode else [])
    env = dict(os.environ, TERM="xterm", NO_COLOR="1")
    if not terminal:
        result = subprocess.run(args, env=env, capture_output=True, timeout=12)
        assert result.returncode == 0, result.stderr
        return result.stdout
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 5, 80, 0, 0))
    try:
        process = subprocess.Popen(args, env=env, stdin=subprocess.DEVNULL,
                                   stdout=slave, stderr=slave)
    finally:
        os.close(slave)
    output = bytearray()
    deadline = time.monotonic() + 12
    try:
        while time.monotonic() < deadline:
            try:
                chunk = os.read(master, 65536)
            except OSError as error:
                if error.errno == errno.EIO:
                    break
                raise
            if not chunk:
                break
            output.extend(chunk)
        else:
            process.kill()
            raise AssertionError("progress fixture exceeded deadline")
        assert process.wait(timeout=2) == 0
    finally:
        os.close(master)
    return bytes(output)


class TerminalModel:
    """Keep main-screen rows and reflow them when terminal dimensions change."""

    def __init__(self, rows=5, columns=80):
        self.rows, self.columns = rows, columns
        self.lines = [""]
        self.breaks = [False]
        self.row = self.column = 0
        self.frames = []
        self.pending = ""
        self.resize_generation = 0
        self.peak_scrollback = 0

    def resize(self, rows, columns):
        old_lines, old_breaks = self.lines, self.breaks
        old_row, old_column = self.row, self.column
        self.rows, self.columns = rows, columns
        self.resize_generation += 1
        self.lines, self.breaks = [], []
        group, cursor = "", None
        for index, line in enumerate(old_lines):
            if index == old_row:
                cursor = len(group) + old_column
            group += line
            if old_breaks[index] or index + 1 == len(old_lines):
                pieces = [group[start:start + columns]
                          for start in range(0, len(group), columns)] or [""]
                first = len(self.lines)
                self.lines.extend(pieces)
                self.breaks.extend([False] * (len(pieces) - 1) + [old_breaks[index]])
                if cursor is not None:
                    self.row = first + min(cursor // columns, len(pieces) - 1)
                    self.column = cursor % columns
                    cursor = None
                group = ""
        self._layout_main()

    @property
    def main(self):
        return "\n".join(self.lines)

    def _layout_main(self):
        self.peak_scrollback = max(self.peak_scrollback,
                                   max(0, len(self.lines) - self.rows))

    def feed(self, data):
        self.pending += data.decode(errors="replace")
        while self.pending:
            if self.pending[0] != "\x1b":
                char, self.pending = self.pending[0], self.pending[1:]
                if char == "\r":
                    self.column = 0
                elif char == "\n":
                    self.breaks[self.row] = True
                    self.row += 1
                    if self.row == len(self.lines):
                        self.lines.append("")
                        self.breaks.append(False)
                else:
                    if self.column >= self.columns:
                        self.row += 1
                        self.column = 0
                        if self.row == len(self.lines):
                            self.lines.append("")
                            self.breaks.append(False)
                    line = self.lines[self.row]
                    if self.column >= len(line):
                        line += " " * (self.column - len(line)) + char
                    else:
                        line = line[:self.column] + char + line[self.column + 1:]
                    self.lines[self.row] = line
                    self.column += 1
                continue
            match = re.match(r"\x1b\[([?0-9;]*)([A-Za-z])", self.pending)
            if not match:
                assert len(self.pending) < 32, repr(self.pending[:32])
                break
            self.pending = self.pending[len(match.group()):]
            parameter, command = match.groups()
            if (parameter, command) == ("2", "K"):
                self.frames.append((self.resize_generation, self.main,
                                    self.rows, self.columns))
                self.lines[self.row] = ""
            elif (parameter, command) == ("1", "A"):
                self.row = max(0, self.row - 1)
            elif command == "m":
                pass  # Semantic color does not move the cursor.
            else:
                raise AssertionError(f"unexpected cursor control: {match.group()!r}")
        self._layout_main()


def reconstruct(data):
    model = TerminalModel()
    model.feed(data)
    assert not model.pending
    return model


def main():
    fixture = sys.argv[1]
    output = run(fixture)
    model = reconstruct(output)
    screen = model.main
    assert model.frames and any("Compiling first " in frame for _, frame, _, _ in model.frames)
    assert any("Compiling first " in frame and "Compiling second " in frame
               for _, frame, _, _ in model.frames)
    assert "Building..." not in screen, screen
    assert screen.index("Compiling first ") < screen.index("Compiling second "), screen
    assert screen.count("Compiling first ") == 1 and screen.count("Compiling second ") == 1, screen
    assert screen.index("APPLICATION_MARKER") > screen.index("Compiling second "), screen
    many = reconstruct(run(fixture, "many")).main
    assert all(many.index(f"Linking target{i} ") < many.index(f"Linking target{i + 1} ")
               for i in range(9)), many
    assert many.index("Compiling first ") < many.index("Compiling second "), many
    incomplete = reconstruct(run(fixture, "incomplete")).main
    assert "Compiling first " in incomplete and "(incomplete)" in incomplete, incomplete
    waiting = reconstruct(run(fixture, "waiting"))
    assert not waiting.frames and "Visit https://registry.example/authorize" in waiting.main
    assert "Waiting for authorization..." in waiting.main
    assert "Waiting for authorization 1." in waiting.main
    assert waiting.main.index("Code: EXAMPLE") < waiting.main.index("Authorization approved")
    plain = run(fixture, terminal=False)
    assert b"\x1b" not in plain and plain.index(b"Compiling first") < plain.index(b"Compiling second"), plain


if __name__ == "__main__":
    main()
