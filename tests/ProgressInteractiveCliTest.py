#!/usr/bin/env python3
"""A real PTY receives one updating line for a slow selected compile task."""
import argparse
import os
from pathlib import Path
import pty
import select
import shutil
import subprocess
import tempfile
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", type=Path, required=True)
    args = parser.parse_args()
    compiler = shutil.which("g++")
    assert compiler
    with tempfile.TemporaryDirectory(prefix="vix-progress-pty-") as temp:
        root = Path(temp)
        (root / "main.cpp").write_text("int main(){return 0;}\n")
        wrapper = root / "slow-compiler"
        wrapper.write_text(
            "#!/bin/sh\n"
            f'if [ "$1" = "--version" ]; then exec "{compiler}" "$@"; fi\n'
            "sleep 1\n"
            f'exec "{compiler}" "$@"\n'
        )
        wrapper.chmod(0o755)
        master, slave = pty.openpty()
        env = dict(os.environ, CXX=str(wrapper), TERM="xterm")
        env.pop("NO_COLOR", None)
        try:
            process = subprocess.Popen([str(args.cli), "build", "main.cpp", "-o", "app"],
                                       cwd=root, env=env, stdin=subprocess.DEVNULL,
                                       stdout=slave, stderr=slave)
        finally:
            os.close(slave)
        output = bytearray()
        deadline = time.monotonic() + 20
        try:
            while time.monotonic() < deadline:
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
                raise AssertionError("PTY build exceeded its bounded deadline")
            assert process.wait(timeout=2) == 0, output.decode(errors="replace")
        finally:
            os.close(master)
        assert (root / "app").is_file()
        assert b"\r\x1b[2K" in output, output.decode(errors="replace")
        assert b"0/1 tasks" in output, output.decode(errors="replace")


if __name__ == "__main__":
    main()
