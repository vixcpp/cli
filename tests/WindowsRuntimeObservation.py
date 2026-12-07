"""Native/script observation contract. Windows CI runs this against the real CLI.
No sanitizer equivalence is asserted: instrumentation is explicitly off here.
"""
import contextlib
import shutil
import os
import signal
import pathlib
import subprocess
import sys
import tempfile
import threading

cli = pathlib.Path(sys.argv[1]).resolve()
@contextlib.contextmanager
def fixture_directory():
    directory = pathlib.Path(tempfile.mkdtemp(prefix="vix-runtime-observation-"))
    try:
        yield str(directory)
    except BaseException:
        print("Failed fixture retained:", directory, file=sys.stderr)
        remaining = 256 * 1024
        for path in sorted(directory.rglob("*")):
            if remaining <= 0:
                break
            if path.is_file() and (path.suffix == ".log" or path.name in ("CMakeConfigureLog.yaml", "CMakeLists.txt")):
                with path.open("rb") as stream:
                    stream.seek(0, 2)
                    count = min(stream.tell(), 65536, remaining)
                    stream.seek(-count, 2)
                    data = stream.read(count)
                remaining -= len(data)
                print("---", path, "(tail) ---", file=sys.stderr)
                print(data.decode("utf-8", errors="replace"), file=sys.stderr)
        raise
    else:
        shutil.rmtree(directory)

with fixture_directory() as temporary:
    root = pathlib.Path(temporary)
    env = os.environ.copy()
    for key, name in (("HOME", "home"), ("XDG_CACHE_HOME", "cache"),
                      ("XDG_CONFIG_HOME", "config"), ("XDG_DATA_HOME", "data")):
        (root / name).mkdir()
        env[key] = str(root / name)
    env["USERPROFILE"] = str(root / "home")
    env["VIX_RUNTIME_TEST"] = "environment value"
    env["NO_COLOR"] = "1"
    source = r'''
#include <fixture/dep.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
int main(int argc, char **argv) {
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
  _setmode(_fileno(stderr), _O_BINARY);
#endif
  if (argc > 1 && std::strcmp(argv[1], "bulk") == 0) {
    const char out[] = {'O', '\0', '\n'};
    const char err[] = {'E', '\0', '\n'};
    for (int i = 0; i < 100000; ++i) {
      std::fwrite(out, 1, sizeof out, stdout);
      std::fwrite(err, 1, sizeof err, stderr);
    }
    return 7;
  }
  std::fputs("READY\n", stdout); std::fflush(stdout);
  char line[64]{};
  if (!std::fgets(line, sizeof line, stdin)) return 8;
  std::printf("ARG=%s\nENV=%s\nINPUT=%s", argc > 1 ? argv[1] : "", std::getenv("VIX_RUNTIME_TEST"), line);
  std::printf("CWD=%s\n", std::filesystem::current_path().generic_string().c_str());
  std::fputs("STDERR\n", stderr);
  return 0;
}
'''
    project = root / "project with spaces"
    include = project / ".vix/deps/fixture.dep/include/fixture"
    include.mkdir(parents=True)
    (include / "dep.hpp").write_text("#pragma once\n")
    (project / "main.cpp").write_text(source)
    (project / "vix.toml").write_text('''format = 1
[project]
name = "runtime-observation"
cxx-standard = "c++20"
[[targets]]
name = "app"
kind = "executable"
sources = ["native.cpp"]
''')
    (project / "native.cpp").write_text(source.replace("#include <fixture/dep.hpp>", ""))
    (project / "vix.lock").write_text('{"dependencies":[{"id":"fixture/dep","header_only":false,"include_roots":["include"]}]}')
    (project / ".vix/vix_deps.cmake").write_text('''add_library(fixture_deps INTERFACE)
add_library(vix::deps ALIAS fixture_deps)
target_include_directories(fixture_deps INTERFACE "${CMAKE_CURRENT_LIST_DIR}/deps/fixture.dep/include")
''')
    # The native manifest has no dependencies; its lock must not inherit the
    # script fixture's legacy local dependency metadata.
    native = root / "native"
    native.mkdir()
    (native / "vix.toml").write_text((project / "vix.toml").read_text())
    (native / "native.cpp").write_text((project / "native.cpp").read_text())
    (project / "vix.toml").unlink()
    for label, cwd, target in (("native", native, []), ("script", project, ["main.cpp"])):
        command = [str(cli), "run", *target, "--diagnostics=off"]
        literal = 'spaces "quotes" & %PATH% ; $HOME'
        child = subprocess.Popen([*command, "--", literal], cwd=cwd, env=env,
                                 stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        ready = []
        reader = threading.Thread(target=lambda: ready.append(child.stdout.readline()))
        reader.start()
        reader.join(90)
        if reader.is_alive():
            child.kill(); reader.join(); child.wait()
            raise AssertionError(f"{label}: no interactive progress before stdin")
        if ready != [b"READY\n"]:
            child.kill()
            out, err = child.communicate()
            raise AssertionError((label, child.returncode, ready, out, err))
        try:
            out, err = child.communicate(b"input value\n", timeout=30)
        except subprocess.TimeoutExpired:
            child.kill(); child.communicate(); raise
        assert child.returncode == 0, (label, child.returncode, out, err)
        assert ("ARG=" + literal + "\n").encode() in out, (label, out)
        assert b"ENV=environment value\nINPUT=input value\n" in out, (label, out)
        reported_cwd = [line[4:].decode() for line in out.splitlines() if line.startswith(b"CWD=")]
        assert len(reported_cwd) == 1, (label, out)
        # Windows may retain an 8.3 spelling inherited from TEMP. Require the
        # same existing directory, not Python's expanded spelling of its name.
        assert pathlib.Path(reported_cwd[0]).is_absolute(), (label, reported_cwd)
        assert os.path.samefile(reported_cwd[0], cwd), (label, reported_cwd, str(cwd))
        assert err == b"STDERR\n", (label, err)
        bulk = subprocess.run([*command, "--", "bulk"], cwd=cwd, env=env,
                              capture_output=True, timeout=60)
        assert bulk.returncode == 7, (label, bulk.returncode)
        assert bulk.stdout == b"O\0\n" * 100000, (label, len(bulk.stdout))
        # A neutral status diagnostic may follow the untouched application stderr.
        assert bulk.stderr.startswith(b"E\0\n" * 100000), (label, len(bulk.stderr))
        assert b"error[R0001]" not in bulk.stderr
        print(label, "interactive stdin, literal argv, environment, binary streams, exit 7: passed")

        interrupted = subprocess.Popen([*command, "--", literal], cwd=cwd, env=env,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            creationflags=subprocess.CREATE_NEW_PROCESS_GROUP)
        ready = []
        reader = threading.Thread(target=lambda: ready.append(interrupted.stdout.readline()))
        reader.start()
        reader.join(30)
        if reader.is_alive() or ready != [b"READY\n"]:
            interrupted.kill(); reader.join(); out, err = interrupted.communicate()
            raise AssertionError((label, "console readiness", ready, out, err))
        try:
            interrupted.send_signal(signal.CTRL_BREAK_EVENT)
            # Keep stdin open: closing it would let the child exit independently
            # and would not test console interruption.
            interrupted.wait(timeout=30)
            out, err = interrupted.communicate()
        except BaseException:
            interrupted.kill(); interrupted.communicate(); raise
        # Native runs preserve normalized child interruption status. The legacy
        # script route treats user interruption as successful command completion.
        expected_interruption = 130 if label == "native" else 0
        assert interrupted.returncode == expected_interruption, (label, "console status", interrupted.returncode, out, err)
        assert b"interrupted by user" in out, (label, "console completion", out, err)
        assert b"error[R" not in err, (label, "console misclassified", err)
        print(label, "READY-gated CTRL_BREAK, open stdin, public interruption status: passed")
