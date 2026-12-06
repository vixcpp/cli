#!/usr/bin/env bash
set -euo pipefail

VIX_BIN="${1:?vix binary required}"
ROOT="$(mktemp -d)"
trap 'rm -rf "$ROOT"' EXIT
export NO_COLOR=1
export CCACHE_DIR="$ROOT/ccache"

fail() { echo "BuildDiagnosticParityContractTest: $*" >&2; exit 1; }

for backend in native external; do
  project="$ROOT/$backend-warning"
  mkdir -p "$project/src"
  cat >"$project/src/main.cpp" <<'CPP'
#warning "vix diagnostic parity"
int main() { return 0; }
CPP
  if [[ "$backend" == native ]]; then
    cat >"$project/vix.toml" <<'TOML'
format = 1
[project]
name = "diagnostic-parity"
[[targets]]
kind = "executable"
name = "app"
sources = ["src/main.cpp"]
TOML
  else
    cat >"$project/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.23)
project(diagnostic_parity LANGUAGES CXX)
add_executable(app src/main.cpp)
CMAKE
  fi
  "$VIX_BIN" build --dir "$project" >"$project/stdout" 2>"$project/stderr" ||
    fail "$backend warning build failed"
  test "$(grep -Fc 'warning[C0000]:' "$project/stderr")" -eq 1 ||
    fail "$backend warning was not rendered exactly once on stderr"
  ! grep -Fq ': warning:' "$project/stdout" ||
    fail "$backend warning leaked into progress stdout"
  if [[ "$backend" == native ]]; then
    grep -Fq 'Build succeeded' "$project/stdout" ||
      fail "native build progress was lost"
  fi
done

for backend in native external; do
  project="$ROOT/$backend-duplicate"
  mkdir -p "$project/src"
  printf 'int duplicate_symbol() { return 1; }\nint main() { return duplicate_symbol(); }\n' >"$project/src/main.cpp"
  printf 'int duplicate_symbol() { return 2; }\n' >"$project/src/extra.cpp"
  if [[ "$backend" == native ]]; then
    cat >"$project/vix.toml" <<'TOML'
format = 1
[project]
name = "diagnostic-parity"
[[targets]]
kind = "executable"
name = "app"
sources = ["src/main.cpp", "src/extra.cpp"]
TOML
  else
    cat >"$project/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.23)
project(diagnostic_parity LANGUAGES CXX)
add_executable(app src/main.cpp src/extra.cpp)
CMAKE
  fi
  if "$VIX_BIN" build --dir "$project" >"$project/stdout" 2>"$project/stderr"; then
    fail "$backend duplicate-symbol build unexpectedly succeeded"
  fi
  test "$(grep -Fc 'error[L0002]:' "$project/stderr")" -eq 1 ||
    fail "$backend duplicate symbol was not rendered exactly once"
  ! grep -Eq 'multiple definition of|duplicate symbol' "$project/stdout" ||
    fail "$backend duplicate symbol was repeated on stdout"
done

echo "BuildDiagnosticParityContractTest passed"
