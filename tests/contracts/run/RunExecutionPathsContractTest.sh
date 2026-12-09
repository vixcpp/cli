#!/usr/bin/env bash
# Current project runs use discovery, positional targets and File API artifacts.
set -euo pipefail
VIX_BIN="${1:?vix binary required}"
ROOT="$(mktemp -d)"; trap 'rm -rf "$ROOT"' EXIT
export HOME="$ROOT/home"; mkdir -p "$HOME" "$ROOT/project/runtime" "$ROOT/project/build"
fail() { echo "RunExecutionPathsContractTest: $*" >&2; exit 1; }
normalize_pty_output() {
  local normalized="${1//$'\r\n'/$'\n'}"
  printf '%s' "${normalized%$'\r'}"
}
PROJECT="$ROOT/project"
mkdir -p "$ROOT/bin"
for helper in docker ssh curl; do
  cat >"$ROOT/bin/$helper" <<'SH'
#!/usr/bin/env sh
printf '%s\n' "$0 $*" >>"$VIX_RETIRED_HELPER_LOG"
exit 0
SH
  chmod +x "$ROOT/bin/$helper"
done
export VIX_RETIRED_HELPER_LOG="$ROOT/retired-helper.log"
export PATH="$ROOT/bin:$PATH"
cat >"$PROJECT/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.20)
project(run_project_contract LANGUAGES CXX)
add_executable(run_project main.cpp)
target_compile_features(run_project PRIVATE cxx_std_20)
CMAKE
cat >"$PROJECT/main.cpp" <<'CPP'
#include <cstdlib>
#include <filesystem>
#include <iostream>
int main(int argc, char **argv) {
  std::cout << "project:" << (argc > 1 ? argv[1] : "") << ':'
            << (std::getenv("RUN_PATH_ENV") ?: "") << ':'
            << std::filesystem::current_path().filename().string() << '\n';
}
CPP
printf 'user-owned\n' >"$PROJECT/build/sentinel"
out="$("$VIX_BIN" run run_project --dir "$PROJECT" --cwd runtime \
  --env RUN_PATH_ENV=ok -- project-arg)" || fail "discovered CMake target did not run"
out="$(normalize_pty_output "$out")"
grep -Fxq 'project:project-arg:ok:runtime' <<<"$out" || fail "target argv/env/cwd were not forwarded"
test -f "$PROJECT/build/sentinel" || fail "user-owned build directory was changed"
if "$VIX_BIN" run "$ROOT/not-a-project-binary" >/dev/null 2>&1; then
  fail "arbitrary binary-path execution was accepted"
fi
for retired in 'http://fixture.invalid/app' 'https://fixture.invalid/app' \
  'ssh://fixture.invalid/app' 'docker://fixture/app' 'container://fixture/app'; do
  if "$VIX_BIN" run "$retired" >/dev/null 2>&1; then fail "retired execution URI was accepted: $retired"; fi
done
test ! -e "$VIX_RETIRED_HELPER_LOG" || fail "a retired execution helper was invoked"
out="$($VIX_BIN run run_project --dir "$PROJECT" -- 'https://fixture.invalid/app')" || fail "URL-like program argument did not run"
out="$(normalize_pty_output "$out")"
grep -Fq 'project:https://fixture.invalid/app:' <<<"$out" || fail "URL-like program argument was not preserved: $out"
# Replay a CMake-reported companion artifact (as MSVC does for debug files).
# The executable must still be selected by File API nameOnDisk, not by count.
NATIVE="$ROOT/native-companion"
mkdir -p "$NATIVE"
cat >"$NATIVE/vix.toml" <<'TOML'
format = 1
[project]
name = "native-companion"
[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]
TOML
printf '#include <cstdio>\nint main() { std::puts("COMPANION_OK"); }\n' >"$NATIVE/main.cpp"
(cd "$NATIVE" && "$VIX_BIN" run --diagnostics=off) >"$NATIVE/first.out" 2>"$NATIVE/first.err" || fail "native artifact baseline"
python3 - "$NATIVE" <<'PYTHON'
import json, pathlib, sys
root = pathlib.Path(sys.argv[1])
changed = 0
for path in root.rglob("target-*.json"):
    data = json.loads(path.read_text())
    if data.get("type") == "EXECUTABLE" and data.get("name") == "app":
        data["artifacts"].append({"path": "companion.pdb"})
        path.write_text(json.dumps(data))
        backend = path.parents[4]
        (backend / "companion.pdb").write_bytes(b"debug companion")
        changed += 1
assert changed == 1, changed
for path in root.rglob("target-snapshot.json"):
    path.unlink()
PYTHON
(cd "$NATIVE" && "$VIX_BIN" run --diagnostics=off) >"$NATIVE/second.out" 2>"$NATIVE/second.err" || { cat "$NATIVE/second.err" >&2; fail "native companion artifact prevented execution"; }
grep -Fq COMPANION_OK "$NATIVE/second.out" || fail "wrong companion artifact selected"

echo "RunExecutionPathsContractTest passed"
