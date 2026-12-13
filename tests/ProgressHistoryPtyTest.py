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
    env = dict(os.environ, NO_COLOR="1")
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


def reconstruct(data):
    rows = [""]
    row = column = 0
    overlap_at = None
    text = data.decode(errors="replace")
    index = 0
    while index < len(text):
        if text.startswith("\x1b[2K", index):
            rows[row] = ""
            index += 4
        elif text.startswith("\x1b[1A", index):
            row = max(0, row - 1)
            column = 0
            index += 4
        elif text[index] == "\r":
            column = 0
            index += 1
        elif text[index] == "\n":
            row += 1
            if row == len(rows):
                rows.append("")
            column = 0
            index += 1
        elif text[index] == "\x1b":
            match = re.match(r"\x1b\[[?0-9;]*[A-Za-z]", text[index:])
            assert match, repr(text[index:index + 12])
            index += len(match.group())
        else:
            line = rows[row]
            if column > len(line):
                line += " " * (column - len(line))
            if column == len(line):
                line += text[index]
            else:
                line = line[:column] + text[index] + line[column + 1:]
            rows[row] = line
            if (overlap_at is None and "Compiling second" in line and
                    "Compiling first" in "\n".join(rows)):
                overlap_at = index
            column += 1
            index += 1
    return "\n".join(rows), overlap_at


def main():
    fixture = sys.argv[1]
    output = run(fixture)
    screen, overlap = reconstruct(output)
    final_clear = output.rfind(b"\r\x1b[2K", 0, output.index(b"APPLICATION_MARKER"))
    assert overlap is not None and overlap < final_clear, (
        "second activity replaced first while both were running", screen)
    assert screen.index("Compiling first ") < screen.index("Compiling second "), screen
    assert screen.count("Compiling first ") == 1 and screen.count("Compiling second ") == 1, screen
    assert screen.index("APPLICATION_MARKER") > screen.index("Compiling second "), screen
    assert b"\x1b" not in output[output.index(b"APPLICATION_MARKER"):]
    many, _ = reconstruct(run(fixture, "many"))
    assert all(many.index(f"Linking target{i} ") < many.index(f"Linking target{i + 1} ")
               for i in range(9)), many
    assert many.index("Compiling first ") < many.index("Compiling second "), many
    incomplete, _ = reconstruct(run(fixture, "incomplete"))
    assert "Compiling first " in incomplete and "(incomplete)" in incomplete, incomplete
    plain = run(fixture, terminal=False)
    assert b"\x1b" not in plain and plain.index(b"Compiling first") < plain.index(b"Compiling second"), plain


if __name__ == "__main__":
    main()
