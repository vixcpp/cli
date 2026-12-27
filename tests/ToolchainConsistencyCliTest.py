#!/usr/bin/env python3
"""Exercise effective Vix-owned policies and the external CMake boundary."""

import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile


CLI = Path(sys.argv[1]).resolve()
ROOT = Path(tempfile.mkdtemp(prefix="vix-toolchain-consistency-"))


def run(args, cwd=ROOT, expected=0, environment=None):
    result = subprocess.run([str(CLI), *map(str, args)], cwd=cwd,
                            env=environment, text=True, capture_output=True, timeout=120)
    if result.returncode != expected:
        raise AssertionError(f"{args}: exit {result.returncode}, expected {expected}\n"
                             f"{result.stdout}{result.stderr}")
    return result.stdout + result.stderr


def binary_from_verbose(output, name="main"):
    match = re.search(r"^cache dir: (.+)$", output, re.MULTILINE)
    assert match, output
    return Path(match.group(1)) / name


def sections(path):
    return subprocess.run(["readelf", "-SW", str(path)], text=True,
                          capture_output=True, check=True).stdout


def dynamic(path):
    return subprocess.run(["readelf", "-d", str(path)], text=True,
                          capture_output=True, check=True).stdout


def artifact(project, name="app"):
    found = list((project / ".vix" / "build").rglob(name))
    found = [path for path in found if path.is_file() and os.access(path, os.X_OK)]
    assert found, project
    return max(found, key=lambda path: path.stat().st_mtime_ns)


version = run(["--version"])
assert version.startswith("vix ") and version.strip() != "vix 3.0.2", version
source = ROOT / "main.cpp"
source.write_text('''#include <iostream>
int main(int argc, char**) {
#ifdef NDEBUG
  std::cout << "NDEBUG=1 ";
#else
  std::cout << "NDEBUG=0 ";
#endif
#ifdef __OPTIMIZE__
  std::cout << "OPT=1\\n";
#else
  std::cout << "OPT=0\\n";
#endif
  volatile int n = argc;
  return n - argc;
}
''')

debug = run([source, "--diagnostics=off", "--verbose"])
assert "NDEBUG=0 OPT=0" in debug, debug
debug_binary = binary_from_verbose(debug)
assert ".debug_info" in sections(debug_binary)
debug_mtime = debug_binary.stat().st_mtime_ns
warm = run([source, "--diagnostics=off", "--verbose", "--", "arg"])
assert "NDEBUG=0 OPT=0" in warm and "rebuild reason: cache hit" in warm, warm
assert debug_binary.stat().st_mtime_ns == debug_mtime

release = run([source, "--release", "--diagnostics=off", "--verbose"])
assert "NDEBUG=1 OPT=1" in release, release
release_binary = binary_from_verbose(release)
assert release_binary != debug_binary
assert "NDEBUG=1 OPT=0" in run([source, "--release", "--diagnostics=off", "-c=-O0"])
release_o2 = run([source, "--release", "--diagnostics=off", "-c=-O2", "--verbose"])
assert "NDEBUG=1 OPT=1" in release_o2 and "optimization: -O2 (CLI)" in release_o2
assert "NDEBUG=0 OPT=1" in run([source, "--release", "--diagnostics=off", "-c=-UNDEBUG"])
assert "NDEBUG=0 OPT=1" in run([source, "--diagnostics=off", "-c=-O2"])
assert "NDEBUG=1 OPT=1" in run([source, "--release", "--san"])
assert "NDEBUG=0 OPT=0" in run([source, "--diagnostics=off", "-c=-std=c++17"])
automatic = run([source, "--verbose"])
explicit = run([source, "--san", "--verbose"])
assert binary_from_verbose(automatic) == binary_from_verbose(explicit)
assert "rebuild reason: cache hit" in explicit, explicit

for name, value in [("headers_a", 11), ("headers_b", 22)]:
    directory = ROOT / name
    directory.mkdir()
    (directory / "policy.hpp").write_text(f"#define POLICY_VALUE {value}\n")
include_source = ROOT / "include_source.cpp"
include_source.write_text('''#include <policy.hpp>
#include <iostream>
int main() { std::cout << POLICY_VALUE << "\\n"; }
''')
include_artifacts = []
for name, value in [("headers_a", 11), ("headers_b", 22)]:
    environment = dict(os.environ, CPATH=str(ROOT / name))
    output = run([include_source, "--diagnostics=off", "--verbose"],
                 environment=environment)
    assert f"{value}\n" in output, output
    include_artifacts.append(binary_from_verbose(output))
assert include_artifacts[0] != include_artifacts[1]
ordered_environment = dict(os.environ)
ordered_environment.pop("CPATH", None)
first = run([include_source, "--diagnostics=off",
             f"-c=-I{ROOT / 'headers_a'}", f"-c=-I{ROOT / 'headers_b'}",
             "--verbose"], environment=ordered_environment)
second = run([include_source, "--diagnostics=off",
              f"-c=-I{ROOT / 'headers_b'}", f"-c=-I{ROOT / 'headers_a'}",
              "--verbose"], environment=ordered_environment)
assert "11\n" in first and "22\n" in second
assert binary_from_verbose(first) != binary_from_verbose(second)

for mode, libraries in [
    ("--asan", ("libasan",)),
    ("--ubsan", ("libubsan",)),
    ("--tsan", ("libtsan",)),
    ("--san", ("libasan", "libubsan")),
]:
    for release_mode in (False, True):
        label = ("release" if release_mode else "debug") + mode[1:]
        output = ROOT / label
        flags = ["--release"] if release_mode else []
        result = run(["build", source, mode, *flags, "--verbose", "-o", output])
        assert output.is_file(), result
        needed = dynamic(output)
        for library in libraries:
            assert library in needed, (label, needed)
        assert ".debug_info" in sections(output), label
        if mode == "--tsan" and not release_mode:
            assert "optimization: -O1" in result, result
        if release_mode:
            assert "optimization: -O3" in result and "NDEBUG: enabled" in result

conflicts = [
    ["--asan", "--tsan"], ["--tsan", "--san"],
    ["--asan", "--ubsan"], ["--san", "--ubsan"],
    ["--asan", "--diagnostics=off"], ["--diagnostics=off", "--asan"],
    ["--asan", "-c=-fsanitize=thread"],
    ["--san", "-c=-fno-sanitize=address"],
    ["--diagnostics=off", "-c=-fsanitize=address"],
]
for options in conflicts:
    output = run([source, *options], expected=2)
    assert "error" in output.lower(), (options, output)
for options in conflicts[:4] + conflicts[6:8]:
    output = run(["build", source, *options], expected=2)
    assert "error" in output.lower(), (options, output)
missing_compiler = run([source, "--diagnostics=off"], expected=2,
                       environment=dict(os.environ, CXX=str(ROOT / "missing-compiler")))
assert "Selected C++ compiler is unavailable" in missing_compiler
wrapper = ROOT / "unqualified-cxx"
wrapper.write_text('#!/bin/sh\nif [ "$1" = "-dM" ]; then echo "unknown compiler"; exit 0; fi\nexec /usr/bin/g++ "$@"\n')
wrapper.chmod(0o755)
wrapper_environment = dict(os.environ, CXX=str(wrapper))
automatic_fallback = run([source, "--verbose"], environment=wrapper_environment)
assert "continuing without instrumentation" in automatic_fallback
assert "NDEBUG=0 OPT=0" in automatic_fallback and "sanitizer: none" in automatic_fallback
assert "libasan" not in dynamic(binary_from_verbose(automatic_fallback))
explicit_unqualified = run([source, "--san"], expected=2,
                           environment=wrapper_environment)
assert "cannot be qualified" in explicit_unqualified

runtime_source = ROOT / "runtime_options.cpp"
runtime_source.write_text('''#include <cstdlib>
#include <iostream>
int main() {
  const char* value = std::getenv("ASAN_OPTIONS");
  std::cout << "ASAN_OPTIONS=" << (value ? value : "<absent>") << "\\n";
}
''')
sanitizer_environment = dict(os.environ)
for option_name in ("ASAN_OPTIONS", "UBSAN_OPTIONS", "TSAN_OPTIONS"):
    sanitizer_environment.pop(option_name, None)
user_options = f"halt_on_error=0:color=always:log_path={ROOT / 'user-asan'}"
runtime = run([runtime_source, "--asan"],
              environment=dict(sanitizer_environment, ASAN_OPTIONS=user_options))
assert user_options in runtime and runtime.count("log_path=") == 1, runtime
runtime_first = run([runtime_source, "--asan", "--verbose"],
                    environment=dict(sanitizer_environment, ASAN_OPTIONS=user_options))
runtime_binary = binary_from_verbose(runtime_first, "runtime_options")
runtime_mtime = runtime_binary.stat().st_mtime_ns
changed_runtime_options = user_options.replace("color=always", "color=never")
runtime_warm = run([runtime_source, "--asan", "--verbose"],
                   environment=dict(sanitizer_environment, ASAN_OPTIONS=changed_runtime_options))
assert changed_runtime_options in runtime_warm
assert "rebuild reason: cache hit" in runtime_warm, runtime_warm
assert runtime_binary.stat().st_mtime_ns == runtime_mtime
empty_runtime = run([runtime_source, "--asan"],
                    environment=dict(sanitizer_environment, ASAN_OPTIONS=""))
assert "ASAN_OPTIONS=" in empty_runtime and "abort_on_error=1" not in empty_runtime, empty_runtime

native_runtime = ROOT / "native-runtime-options"
native_runtime.mkdir()
(native_runtime / "vix.toml").write_text('''format = 1
[project]
name = "runtime-options"
[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]
''')
(native_runtime / "main.cpp").write_text(runtime_source.read_text())
native_default = run(["run", "--asan"], cwd=native_runtime,
                     environment=sanitizer_environment)
assert "ASAN_OPTIONS=abort_on_error=1" in native_default, native_default
native_empty = run(["run", "--asan"], cwd=native_runtime,
                   environment=dict(sanitizer_environment, ASAN_OPTIONS=""))
assert "ASAN_OPTIONS=:log_path=" in native_empty, native_empty
assert "abort_on_error=1" not in native_empty, native_empty

fallback = ROOT / "cmake-backed-script"
include = fallback / ".vix" / "deps" / "fixture.dep" / "include" / "fixture"
include.mkdir(parents=True)
(include / "dep.hpp").write_text("#pragma once\n")
(fallback / "vix.lock").write_text(
    '{"dependencies":[{"id":"fixture/dep","header_only":false,"include_roots":["include"]}]}')
(fallback / ".vix" / "vix_deps.cmake").write_text('''add_library(vix_deps INTERFACE)
add_library(vix::deps ALIAS vix_deps)
target_include_directories(vix_deps INTERFACE "${CMAKE_CURRENT_LIST_DIR}/deps/fixture.dep/include")
''')
fallback_source = fallback / "fallback.cpp"
fallback_source.write_text('''#include <fixture/dep.hpp>
#include <iostream>
int main() {
#ifdef NDEBUG
  std::cout << "FALLBACK_NDEBUG=1 ";
#else
  std::cout << "FALLBACK_NDEBUG=0 ";
#endif
#ifdef __OPTIMIZE__
  std::cout << "OPT=1\\n";
#else
  std::cout << "OPT=0\\n";
#endif
}
''')
fallback_debug = run([fallback_source, "--diagnostics=off"], cwd=fallback)
assert "FALLBACK_NDEBUG=0 OPT=0" in fallback_debug, fallback_debug
fallback_release = run([fallback_source, "--release", "--diagnostics=off"], cwd=fallback)
assert "FALLBACK_NDEBUG=1 OPT=1" in fallback_release, fallback_release

native = ROOT / "native"
native.mkdir()
(native / "vix.toml").write_text('''format = 1
[project]
name = "policy"
[[targets]]
name = "lib"
kind = "static"
sources = ["lib.cpp"]
[[targets]]
name = "app"
kind = "executable"
sources = ["app.cpp"]
[targets.uses]
private = ["lib"]
[[tests]]
name = "smoke"
target = "app"
''')
(native / "lib.cpp").write_text("int answer() { return 42; }\n")
(native / "app.cpp").write_text('''#include <iostream>
int answer();
int main() {
#ifdef NDEBUG
  std::cout << "NDEBUG=1 ";
#else
  std::cout << "NDEBUG=0 ";
#endif
#ifdef __OPTIMIZE__
  std::cout << "OPT=1 ";
#else
  std::cout << "OPT=0 ";
#endif
  std::cout << answer() << "\\n";
}
''')
run(["build", "--release"], cwd=native)
native_release = artifact(native)
assert "NDEBUG=1 OPT=1 42" in subprocess.check_output([native_release], text=True)
release_mtime = native_release.stat().st_mtime_ns
native_warm = run(["build", "--release", "--verbose"], cwd=native)
assert "NDEBUG: enabled" in native_warm and "cache: HIT" in native_warm
assert native_release.stat().st_mtime_ns == release_mtime
release_test = run(["test", "--release", "--verbose"], cwd=native)
assert "profile: Release" in release_test and "sanitizer: none" in release_test
assert "cache: HIT" in release_test, release_test
assert native_release.stat().st_mtime_ns == release_mtime
link_environment = dict(os.environ, LDFLAGS="-Wl,--as-needed")
run(["build", "--release"], cwd=native, environment=link_environment)
native_link_variant = artifact(native)
assert native_link_variant != native_release
run(["build", "--release"], cwd=native)
assert native_release.stat().st_mtime_ns == release_mtime
run(["build", "--release", "--asan"], cwd=native)
native_asan = artifact(native)
assert native_asan != native_release
assert "libasan" in dynamic(native_asan)
assert ".debug_info" in sections(native_asan)
asan_archive = native_asan.with_name("liblib.a")
symbols = subprocess.run(["nm", "-A", str(asan_archive)], text=True,
                         capture_output=True, check=True).stdout
assert "__asan_init" in symbols
release_san_test = run(["test", "--release", "--san", "--verbose"], cwd=native)
assert "profile: Release" in release_san_test
assert "sanitizer: Address + Undefined" in release_san_test
run(["build", "--release"], cwd=native)
assert native_release.stat().st_mtime_ns == release_mtime
run(["build"], cwd=native)
native_debug = artifact(native)
assert "NDEBUG=0 OPT=0 42" in subprocess.check_output([native_debug], text=True)
assert ".debug_info" in sections(native_debug)
debug_without_diagnostics = run(["test", "--diagnostics=off", "--verbose"], cwd=native)
assert "profile: Debug" in debug_without_diagnostics
assert "sanitizer: none" in debug_without_diagnostics
debug_auto = run(["test", "--verbose"], cwd=native)
assert "profile: Debug" in debug_auto
assert "sanitizer: Address + Undefined" in debug_auto
native_tsan_build = run(["build", "--tsan", "--verbose"], cwd=native)
assert "optimization: -O1" in native_tsan_build, native_tsan_build
native_tsan = artifact(native)
assert "libtsan" in dynamic(native_tsan)
assert "OPT=1" in subprocess.check_output(["strings", str(native_tsan)], text=True)
tsan_archive = native_tsan.with_name("liblib.a")
tsan_symbols = subprocess.run(["nm", "-A", str(tsan_archive)], text=True,
                              capture_output=True, check=True).stdout
assert "__tsan_init" in tsan_symbols

external = ROOT / "external"
external.mkdir()
(external / "CMakeLists.txt").write_text('''cmake_minimum_required(VERSION 3.20)
project(external LANGUAGES CXX)
add_executable(app main.cpp)
''')
(external / "main.cpp").write_text("int main() { return 0; }\n")
run(["build"], cwd=external)
caches = list((external / ".vix" / "build").rglob("CMakeCache.txt"))
assert len(caches) == 1, caches
cache = caches[0].read_text()
for field in ["CMAKE_EXE_LINKER_FLAGS", "CMAKE_SHARED_LINKER_FLAGS"]:
    assert f"{field}:STRING=" in cache
    assert "-fuse-ld=mold" not in cache
run(["run", "app", "--diagnostics=off"], cwd=external)
assert "-fuse-ld=mold" not in caches[0].read_text()
unavailable = run(["build", "--linker-mode=mold"], cwd=external, expected=2,
                  environment=dict(os.environ, PATH=""))
assert "mold not found on PATH" in unavailable, unavailable
if shutil.which("mold"):
    run(["build", "--linker-mode=mold"], cwd=external)
    explicit_caches = list((external / ".vix" / "build").rglob("CMakeCache.txt"))
    assert any("CMAKE_EXE_LINKER_FLAGS:STRING=-fuse-ld=mold" in path.read_text()
               for path in explicit_caches)

owned = ROOT / "external-owned-sanitizer"
owned.mkdir()
(owned / "CMakeLists.txt").write_text('''cmake_minimum_required(VERSION 3.20)
project(owned LANGUAGES CXX)
add_executable(app main.cpp)
target_compile_options(app PRIVATE -fsanitize=undefined)
target_link_options(app PRIVATE -fsanitize=undefined)
''')
(owned / "main.cpp").write_text('''int main() {
  volatile int value = 1;
  return (value + 1) - 2;
}
''')
run(["run", "app", "--diagnostics=off"], cwd=owned)
assert "libubsan" in dynamic(artifact(owned))
rejected = run(["run", "app", "--asan"], cwd=owned, expected=2)
assert "external CMake" in rejected

original_source = source.read_text()
source.write_text("int main( {\n")
failure = run([source, "--diagnostics=off"], expected=1)
assert "NDEBUG=" not in failure
source.write_text(original_source)
recovered = run([source, "--diagnostics=off", "--verbose"])
assert "NDEBUG=0 OPT=0" in recovered

print(f"toolchain consistency fixture passed: {ROOT}")
