#!/usr/bin/env python3
"""Run copied owner failures with real sanitizer and process evidence on Linux."""

import os
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile
import time


def require(condition, description, result=None):
    if not condition:
        raise AssertionError(f"{description}: {result!r}")


def execute(cli, work, env, source, *options):
    return subprocess.run((str(cli), "run", source, *options), cwd=work, env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=30, check=False)


def main():
    cli = Path(sys.argv[1]).resolve(strict=True)
    fixtures = Path(__file__).with_name("fixtures") / "owner_diagnostics"
    with tempfile.TemporaryDirectory(prefix="vix-owner-runtime-") as directory:
        work = Path(directory)
        for name in ("abort.cpp", "error1.cpp", "condvar_misuse.cpp",
                     "data_race.cpp", "deadlock.cpp"):
            shutil.copy2(fixtures / name, work / name)
        deadlock_source = work / "deadlock.cpp"
        deadlock_source.write_text(
            deadlock_source.read_text().replace("#include <chrono>",
                                                "#include <fstream>\n#include <chrono>")
            .replace("  using namespace std::chrono_literals;",
                     '  std::ofstream("deadlock.started") << "ready";\n'
                     "  using namespace std::chrono_literals;")
        )
        shutil.copy2(fixtures.parent / "runtime" / "lock_order_inversion.cpp",
                     work / "lock_order_inversion.cpp")
        (work / "signal.cpp").write_text(
            "#include <csignal>\nint main() { std::raise(SIGSEGV); }\n")
        (work / "home").mkdir()
        env = dict(os.environ, HOME=str(work / "home"),
                   XDG_CACHE_HOME=str(work / "cache"), NO_COLOR="1")
        env.pop("TSAN_OPTIONS", None)
        env.pop("UBSAN_OPTIONS", None)

        aborted = execute(cli, work, env, "abort.cpp", "--diagnostics=off")
        require(aborted.returncode == 134 and b"error[R4001]" in aborted.stderr and
                b"error[R1001]" not in aborted.stderr,
                "SIGABRT was not reported as process abort", aborted.stderr)
        segfault = execute(cli, work, env, "signal.cpp", "--diagnostics=off")
        require(segfault.returncode == 139 and b"error[R4002]" in segfault.stderr and
                b"error[R1001]" not in segfault.stderr,
                "SIGSEGV was misclassified as null access", segfault.stderr)
        null_access = execute(cli, work, env, "error1.cpp", "--ubsan")
        require(null_access.returncode != 0 and b"error[R1001]" in null_access.stderr and
                b"error1.cpp:5:10" in null_access.stderr,
                "explicit UBSan lost confirmed null access", null_access.stderr)
        mutex = execute(cli, work, env, "condvar_misuse.cpp", "--tsan")
        require(mutex.returncode == 66 and b"error[R3002]" in mutex.stderr and
                b"condvar_misuse.cpp:20" in mutex.stderr,
                "TSan mutex ownership report was not classified", mutex.stderr)
        race = execute(cli, work, env, "data_race.cpp", "--tsan")
        require(race.returncode == 66 and b"error[R3001]" in race.stderr and
                b"related (conflicting access)" in race.stderr,
                "TSan data race or related location was lost", race.stderr)
        order_env = dict(env, TSAN_OPTIONS="halt_on_error=1:detect_deadlocks=1")
        order = execute(cli, work, order_env, "lock_order_inversion.cpp", "--tsan")
        require(order.returncode == 66 and b"error[R3003]" in order.stderr and
                b"lock_order_inversion.cpp:7" in order.stderr and
                b"lock_order_inversion.cpp:8" in order.stderr and
                b"related (lock order B)" in order.stderr,
                "TSan lock-order inversion lost its reported acquisition sites", order.stderr)

        # Silence is not a deadlock report. An external user interrupt should
        # remain distinct from the application's synchronization state.
        waiting = subprocess.Popen((str(cli), "run", "deadlock.cpp", "--diagnostics=off"),
                                   cwd=work, env=env, stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE, start_new_session=True)
        try:
            started = work / "deadlock.started"
            deadline = time.monotonic() + 30
            while not started.exists() and waiting.poll() is None and time.monotonic() < deadline:
                time.sleep(0.05)
            require(started.exists(), "silent application did not start")
            time.sleep(0.25)
            require(waiting.poll() is None, "silent application ended before interruption")
            os.killpg(waiting.pid, signal.SIGINT)
            out, err = waiting.communicate(timeout=10)
            require(waiting.returncode == 130 and b"Cancelled running program" in err and
                    b"error[R3003]" not in err and b"deadlock detected" not in err.lower(),
                    "silent wait was presented as a confirmed deadlock", (out, err))
        finally:
            if waiting.poll() is None:
                os.killpg(waiting.pid, signal.SIGKILL)
                waiting.communicate(timeout=5)


if __name__ == "__main__":
    main()
