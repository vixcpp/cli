#!/usr/bin/env python3
"""Reconstruct the PTY screen to catch activity replacement and reordering."""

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
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 4, 28, 0, 0))
    try:
        process = subprocess.Popen(args, env=env, stdin=subprocess.DEVNULL,
                                   stdout=slave, stderr=slave)
    finally:
        os.close(slave)
    output = bytearray()
    deadline = time.monotonic() + 12
    resized = False
    try:
        while time.monotonic() < deadline:
            if not resized and time.monotonic() > deadline - 11.3:
                fcntl.ioctl(master, termios.TIOCSWINSZ, struct.pack("HHHH", 5, 80, 0, 0))
                resized = True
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
    """Reflow the main screen while the disposable live screen repaints itself."""

    def __init__(self, rows=4, columns=28):
        self.rows, self.columns = rows, columns
        self.main = ""
        self.alternate = ""
        self.in_alternate = False
        self.frames = []
        self.pending = ""
        self.resize_generation = 0
        self.peak_scrollback = 0

    def resize(self, rows, columns):
        self.rows, self.columns = rows, columns
        self.resize_generation += 1
        self._layout_main()

    def _layout_main(self):
        physical = []
        for line in self.main.split("\n"):
            physical.extend(line[index:index + self.columns]
                            for index in range(0, len(line), self.columns))
            if not line:
                physical.append("")
        self.peak_scrollback = max(self.peak_scrollback,
                                   max(0, len(physical) - self.rows))

    def _save_frame(self):
        if self.alternate:
            self.frames.append((self.resize_generation, self.alternate,
                                self.rows, self.columns))

    def feed(self, data):
        self.pending += data.decode(errors="replace")
        while self.pending:
            if self.pending[0] != "\x1b":
                char, self.pending = self.pending[0], self.pending[1:]
                if char != "\r":
                    if self.in_alternate:
                        self.alternate += char
                    else:
                        self.main += char
                continue
            match = re.match(r"\x1b\[([?0-9;]*)([A-Za-z])", self.pending)
            if not match:
                assert len(self.pending) < 32, repr(self.pending[:32])
                break
            self.pending = self.pending[len(match.group()):]
            parameter, command = match.groups()
            if (parameter, command) == ("?1049", "h"):
                assert not self.in_alternate
                self.in_alternate = True
                self.alternate = ""
            elif (parameter, command) == ("?1049", "l"):
                assert self.in_alternate
                self._save_frame()
                self.in_alternate = False
            elif (parameter, command) == ("", "H"):
                assert self.in_alternate
                self._save_frame()
                self.alternate = ""
            elif (parameter, command) == ("2", "J"):
                assert self.in_alternate
            elif command == "m":
                pass  # Semantic color does not move the cursor.
            else:
                raise AssertionError(f"unexpected cursor control: {match.group()!r}")
        self._layout_main()


def reconstruct(data):
    model = TerminalModel()
    model.feed(data)
    assert not model.pending and not model.in_alternate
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
