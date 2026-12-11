#!/usr/bin/env bash
set -euo pipefail

VIX_BIN="${1:?path to vix executable required}"
ROOT="$(mktemp -d)"
if [[ "${VIX_KEEP_NATIVE_PLANNER_TEST:-0}" != 1 ]]; then
  trap 'rm -rf "$ROOT"' EXIT
fi
PROJECT="$ROOT/project with spaces"
mkdir -p "$PROJECT/include" "$ROOT/home" "$ROOT/tools"
for tool in strace grep find stat cat rm as ld timeout; do
  ln -s "/usr/bin/$tool" "$ROOT/tools/$tool"
done
export HOME="$ROOT/home"
export VIX_NATIVE_ENGINE_PLANNER=1
export CXX="${VIX_PLANNER_CXX:-/usr/bin/g++}"
export AR="${VIX_PLANNER_AR:-/usr/bin/ar}"
export PATH="$ROOT/tools"
if [[ -n "${VIX_PLANNER_SDK_PREFIX:-}" ]]; then
  export VIX_SELECTED_SDK_PREFIX="$VIX_PLANNER_SDK_PREFIX"
fi

fail() { echo "NativeEnginePlannerCliTest: $*" >&2; exit 1; }

cat >"$PROJECT/vix.toml" <<'TOML'
format = 1
[project]
name = "planner-consumer"

[[targets]]
name = "base"
kind = "static"
sources = ["base.cpp"]
[targets.includes]
public = ["include"]
[targets.definitions]
public = ["PLANNER_VALUE=41"]

[[targets]]
name = "math"
kind = "static"
sources = ["math.cpp"]
[targets.uses]
public = ["base"]

[[targets]]
name = "network"
kind = "static"
sources = ["network.cpp"]
[targets.uses]
public = ["base"]

[[targets]]
name = "api"
kind = "interface"
[targets.includes]
interface = ["include"]

[[targets]]
name = "shared"
kind = "shared"
sources = ["shared.cpp"]

[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]
[targets.uses]
private = ["math", "network", "api", "shared"]

[[tests]]
name = "planner-smoke"
target = "app"
TOML
cat >"$PROJECT/include/value.hpp" <<'HPP'
#pragma once
#if PLANNER_VALUE != 41
#error public definition did not propagate
#endif
inline int base_value() { return 41; }
int value();
int network_value();
HPP
cat >"$PROJECT/base.cpp" <<'CPP'
#include "value.hpp"
int base_anchor() { return base_value(); }
CPP
cat >"$PROJECT/math.cpp" <<'CPP'
#include "value.hpp"
int value() { return base_value() + 1; }
CPP
cat >"$PROJECT/network.cpp" <<'CPP'
#include "value.hpp"
int network_value() { return base_value() + 1; }
CPP
cat >"$PROJECT/shared.cpp" <<'CPP'
int shared_value() { return 1; }
CPP
cat >"$PROJECT/main.cpp" <<'CPP'
#include <iostream>
#include "value.hpp"
int shared_value();
int main() { std::cout << "PLANNER_VALUE=" << value() + network_value() + shared_value() << '\n'; }
CPP

run_trace() {
  local label="$1"; shift
  (cd "$PROJECT" && "$ROOT/tools/strace" -f -s 4096 -e trace=execve -o "$ROOT/$label.trace" "$VIX_BIN" "$@") \
    >"$ROOT/$label.out" 2>"$ROOT/$label.err" || {
      cat "$ROOT/$label.out" "$ROOT/$label.err" >&2
      fail "$label failed"
    }
  if grep -E 'execve\("[^\"]*/(cmake|ninja)"' "$ROOT/$label.trace"; then
    fail "$label invoked CMake or Ninja"
  fi
}
run_plain() {
  local label="$1"; shift
  (cd "$PROJECT" && "$VIX_BIN" "$@") >"$ROOT/$label.out" 2>"$ROOT/$label.err" || {
    cat "$ROOT/$label.out" "$ROOT/$label.err" >&2
    fail "$label failed"
  }
}

run_plain build build app
for event in "Compiling base" "Compiling math" "Compiling network" "Compiling shared" "Compiling app" \
             "Linking base" "Linking math" "Linking network" "Linking shared" "Linking app"; do
  grep -Fq "$event" "$ROOT/build.out" || fail "missing observed Engine event: $event"
done
# CMake and Ninja are absent from PATH for the cold build. A separate manual
# execve trace qualifies the precise linker argv without ptrace during CTest.
APP_ARTIFACT="$(find "$PROJECT/.vix/build" -type f -name app -perm -u+x -print -quit)"
test -n "$APP_ARTIFACT" || fail "planned executable artifact was not published"
BEFORE="$(stat -c '%i:%s:%Y' "$APP_ARTIFACT")"

run_trace warm build app
grep -Fq 'Up to date app' "$ROOT/warm.out" || fail "warm build did not report verified no-work"
! grep -Fq 'VIX_NATIVE_EVENT|' "$ROOT/warm.out" "$ROOT/warm.err" || fail "planner status leaked into build output"
AFTER="$(stat -c '%i:%s:%Y' "$APP_ARTIFACT")"
[[ "$BEFORE" == "$AFTER" ]] || fail "warm build replaced the artifact"

run_plain run run app
grep -Fq 'PLANNER_VALUE=85' "$ROOT/run.out" "$ROOT/run.err" || fail "Run did not execute planned artifact"
! grep -Fq 'VIX_NATIVE_EVENT|' "$ROOT/run.out" || fail "planner progress leaked into application stdout"

cat >"$PROJECT/include/value.hpp" <<'HPP'
#pragma once
#if PLANNER_VALUE != 41
#error public definition did not propagate
#endif
inline int base_value() { return 50; }
int value();
int network_value();
HPP
run_plain header build app
for target in base math network app; do
  grep -Fq "Compiling $target" "$ROOT/header.out" || fail "header change did not rebuild $target"
done
run_plain header-run run app
grep -Fq 'PLANNER_VALUE=103' "$ROOT/header-run.out" "$ROOT/header-run.err" || fail "transitive header edit did not update the executable"

printf '\n// force the registered test target to rebuild\n' >>"$PROJECT/main.cpp"
run_plain test test --verbose
grep -Fq 'PLANNER_VALUE=103' "$ROOT/test.out" "$ROOT/test.err" || fail "Test did not execute its registered target"
grep -Fq 'Compiling app' "$ROOT/test.err" || fail "Test did not build through the shared Engine plan"

run_plain dev-prime run --diagnostics=off app
set +e
(cd "$PROJECT" && "$ROOT/tools/timeout" --preserve-status --signal=INT --kill-after=1 1 \
  "$VIX_BIN" dev --diagnostics=off) >"$ROOT/dev.out" 2>"$ROOT/dev.err"
DEV_STATUS=$?
set -e
[[ "$DEV_STATUS" == 0 || "$DEV_STATUS" == 124 || "$DEV_STATUS" == 130 ]] || {
  cat "$ROOT/dev.out" "$ROOT/dev.err" >&2
  fail "dev exited unexpectedly with $DEV_STATUS"
}
grep -Fq 'PLANNER_VALUE=103' "$ROOT/dev.out" "$ROOT/dev.err" || fail "Dev did not run the common planned artifact"

if [[ -n "${VIX_PLANNER_SDK_PREFIX:-}" ]]; then
  cat >>"$PROJECT/vix.toml" <<'TOML'

[[targets]]
name = "sdkapp"
kind = "executable"
sources = ["sdk.cpp"]
TOML
  cat >"$PROJECT/sdk.cpp" <<'CPP'
#include <vix/Print.hpp>
int main() { vix::print("VIX_STANDARD_DIRECT_OK"); }
CPP
  run_plain sdk run --diagnostics=off sdkapp
  grep -Fq 'VIX_STANDARD_DIRECT_OK' "$ROOT/sdk.out" "$ROOT/sdk.err" ||
    fail "installed Vix Standard header was unavailable to the native planner"
fi

echo "NativeEnginePlannerCliTest passed"
