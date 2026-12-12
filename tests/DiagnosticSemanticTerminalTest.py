#!/usr/bin/env python3
"""Exercise the central diagnostic renderer through a real terminal sink."""

import errno
import os
import pathlib
import pty
import re
import subprocess
import sys
import tempfile


def run(cli, root, source, compiler, terminal, no_color=False):
    env = os.environ.copy()
    env["CXX"] = compiler
    env.pop("NO_COLOR", None)
    if no_color:
        env["NO_COLOR"] = "1"
    args = [cli, "run", source, "-c", "-Wall", "-Wextra"]
    if terminal:
        master, slave = pty.openpty()
        try:
            proc = subprocess.Popen(args, cwd=root, env=env,
                                    stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                    stderr=slave)
            os.close(slave)
            slave = -1
            chunks = []
            while True:
                try:
                    chunk = os.read(master, 65536)
                except OSError as error:
                    if error.errno == errno.EIO:
                        break
                    raise
                if not chunk:
                    break
                chunks.append(chunk)
            stdout = proc.communicate(timeout=30)[0]
            return proc.returncode, stdout, b"".join(chunks)
        finally:
            os.close(master)
            if slave >= 0:
                os.close(slave)
    proc = subprocess.run(args, cwd=root, env=env, stdin=subprocess.DEVNULL,
                          capture_output=True, timeout=30)
    return proc.returncode, proc.stdout, proc.stderr


def check(condition, message, evidence):
    if not condition:
        raise AssertionError(message + "\n" + evidence.decode(errors="replace"))


def main():
    cli = str(pathlib.Path(sys.argv[1]).resolve())
    compilers = [name for name in ("g++", "clang++") if shutil.which(name)]
    if not compilers:
        return
    with tempfile.TemporaryDirectory(prefix="vix diagnostic terminal ") as directory:
        root = pathlib.Path(directory)
        (root / "warn.cpp").write_text(
            "int main() { int unused = 1; return 0; }\n")
        (root / "error.cpp").write_text(
            "int main() { int value = \"hello\"; return value; }\n")
        for compiler in compilers:
            status, _, warning = run(cli, root, "warn.cpp", compiler, True)
            check(status == 0 and b"\x1b[1;93mwarning[C5001]\x1b[0m" in warning,
                  "warning heading lost its semantic color", warning)
            check(b"\x1b[1;94m-->\x1b[0m warn.cpp" in warning and
                  re.search(rb"\x1b\[1;94m\d+\x1b\[0m \x1b\[1;94m\|\x1b\[0m", warning),
                  "warning location or gutter lost its semantic color", warning)
            check(re.search(rb"\x1b\[1;93m\^~*\x1b\[0m", warning),
                  "warning underline lost its semantic color", warning)
            status, _, error = run(cli, root, "error.cpp", compiler, True)
            check(status != 0 and b"\x1b[1;91merror[" in error and
                  re.search(rb"\x1b\[1;91m\^~*\x1b\[0m", error),
                  "error heading or underline lost its semantic color", error)
            status, _, plain = run(cli, root, "error.cpp", compiler, False)
            check(status != 0 and b"\x1b" not in plain and b"--> error.cpp" in plain,
                  "redirected diagnostic contains ANSI or lost its location", plain)
            status, _, suppressed = run(cli, root, "error.cpp", compiler, True, True)
            check(status != 0 and b"\x1b" not in suppressed,
                  "NO_COLOR did not suppress terminal styling", suppressed)


if __name__ == "__main__":
    import shutil
    main()
