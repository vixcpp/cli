#!/usr/bin/env bash
# Build owns user-facing progress; implicit run builds stay silent on success.
set -euo pipefail
VIX_BIN="${1:?vix binary required}"
ROOT="$(mktemp -d)"; trap 'rm -rf "$ROOT"' EXIT
export HOME="$ROOT/home"; mkdir -p "$HOME" "$ROOT/project"
PROJECT="$ROOT/project"
normalize_pty_output() {
  local normalized="${1//$'\r\n'/$'\n'}"
  printf '%s' "${normalized%$'\r'}"
}
cat >"$PROJECT/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.20)
project(output_contract LANGUAGES CXX)
add_library(math STATIC math.cpp)
add_executable(app main.cpp)
target_link_libraries(app PRIVATE math)
CMAKE
cat >"$PROJECT/math.cpp" <<'CPP'
int answer() { return 42; }
CPP
cat >"$PROJECT/main.cpp" <<'CPP'
#include <iostream>
int main() { std::cout << "OUTPUT_CONTRACT_MARKER\n"; }
CPP
VIX_GRAPH_EXECUTOR=off "$VIX_BIN" build app --dir "$PROJECT" >"$ROOT/build.out" 2>&1
if ! grep -Eiq 'Compiling.*app|Finished.*app' "$ROOT/build.out"; then
  cat "$ROOT/build.out" >&2; echo 'vix build did not present Vix-owned build progress' >&2; exit 1
fi
for event in 'Compiling math' 'Compiling app' 'Linking libmath.a' 'Linking app'; do
  if ! grep -Fq "$event" "$ROOT/build.out"; then
    cat "$ROOT/build.out" >&2; echo "missing observed build event: $event" >&2; exit 1
  fi
done
if grep -Eiq 'ninja:|cmake --build|-- Configuring done|-- Generating done|\[[0-9]+/[0-9]+\] Building|\] Linking CXX' "$ROOT/build.out"; then
  cat "$ROOT/build.out" >&2; echo 'raw backend progress leaked from vix build' >&2; exit 1
fi
VIX_GRAPH_EXECUTOR=off "$VIX_BIN" build app --dir "$PROJECT" >"$ROOT/warm.out" 2>&1
if ! grep -Fq 'Up to date app' "$ROOT/warm.out"; then
  cat "$ROOT/warm.out" >&2; echo 'verified no-work build was not reported' >&2; exit 1
fi
if grep -Eq 'Compiling|Linking|Finished|ninja:' "$ROOT/warm.out"; then
  cat "$ROOT/warm.out" >&2; echo 'no-work build reported backend activity' >&2; exit 1
fi
GRAPH_PROJECT="$ROOT/graph-project"
mkdir -p "$GRAPH_PROJECT"
cp "$PROJECT/CMakeLists.txt" "$PROJECT/math.cpp" "$PROJECT/main.cpp" "$GRAPH_PROJECT/"
"$VIX_BIN" build app --dir "$GRAPH_PROJECT" >"$ROOT/graph-build.out" 2>&1
for event in 'Compiling math' 'Compiling app' 'Linking libmath.a' 'Linking app'; do
  if ! grep -Fq "$event" "$ROOT/graph-build.out"; then
    cat "$ROOT/graph-build.out" >&2; echo "missing graph build event: $event" >&2; exit 1
  fi
done
graph_artifact="$(find "$GRAPH_PROJECT/.vix/build" -type f -name app -perm -u+x -print -quit)"
test -n "$graph_artifact"
graph_before="$(stat -c '%i:%s:%y' "$graph_artifact")"
"$VIX_BIN" build app --dir "$GRAPH_PROJECT" >"$ROOT/graph-warm.out" 2>&1
graph_after="$(stat -c '%i:%s:%y' "$graph_artifact")"
test "$graph_before" = "$graph_after"
if ! grep -Fq 'Up to date app' "$ROOT/graph-warm.out" ||
   grep -Eq 'Compiling|Linking|Compiled|Finished|ninja:' "$ROOT/graph-warm.out"; then
  cat "$ROOT/graph-warm.out" >&2; echo 'graph warm build fabricated work' >&2; exit 1
fi
run_output="$("$VIX_BIN" run app --dir "$PROJECT" 2>&1)"
run_output="$(normalize_pty_output "$run_output")"
grep -Fxq 'OUTPUT_CONTRACT_MARKER' <<<"$run_output"
if grep -Eiq 'ninja:|no work to do|cmake --build|-- Configuring done|-- Generating done|\[[0-9]+/[0-9]+\] Building|\] Linking CXX' <<<"$run_output"; then
  printf '%s\n' "$run_output" >&2; echo 'successful implicit build chatter leaked from vix run' >&2; exit 1
fi
echo "BuildProgressCliTest passed"
