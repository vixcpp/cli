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
    grep -Fq 'Compiling app' "$project/stdout" ||
      fail "native compilation event was lost"
    grep -Fq 'Linking app' "$project/stdout" ||
      fail "native link event was lost"
    grep -Fq 'Finished debug build' "$project/stdout" ||
      fail "native build progress was lost"
    "$VIX_BIN" build --dir "$project" >"$project/warm-stdout" 2>"$project/warm-stderr" ||
      fail "native warm build failed"
    grep -Fxq '  Up to date' "$project/warm-stdout" ||
      fail "native no-work evidence was not presented"
    ! grep -Fq 'ninja: no work to do.' "$project/warm-stdout" ||
      fail "native warm build exposed backend output"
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
  test "$(grep -Fc 'error[L2001]:' "$project/stderr")" -eq 1 ||
    fail "$backend duplicate symbol was not rendered exactly once"
  ! grep -Eq 'multiple definition of|duplicate symbol' "$project/stdout" ||
    fail "$backend duplicate symbol was repeated on stdout"
done

# Preserve the existing ownership explanation through semantic construction.
for backend in native external; do
  project="$ROOT/$backend-warning"
  cat >"$project/src/main.cpp" <<'CPP'
#include <memory>
int main() { auto owner = std::make_unique<int>(3); auto copy = owner; }
CPP
  if "$VIX_BIN" build --dir "$project" >"$project/stdout" 2>"$project/stderr"; then
    fail "$backend invalid ownership copy succeeded"
  fi
  test "$(grep -Fc '= help: use std::move to transfer ownership or pass the std::unique_ptr by reference' "$project/stderr")" -eq 1 ||
    fail "$backend specialized explanation was lost or duplicated"
  ! grep -Fq 'hint: ' "$project/stderr" || fail "$backend legacy renderer also ran"
done
mkdir -p "$ROOT/home"
if HOME="$ROOT/home" "$VIX_BIN" run "$ROOT/native-warning/src/main.cpp" --diagnostics=off >"$ROOT/direct.stdout" 2>"$ROOT/direct.stderr"; then
  fail "direct-source invalid ownership copy succeeded"
fi
test "$(grep -Fc '= help: use std::move to transfer ownership or pass the std::unique_ptr by reference' "$ROOT/direct.stderr")" -eq 1 ||
  fail "direct-source specialized explanation was lost or duplicated"

# Native configure failures may have structured context but no captured streams.
project="$ROOT/native-configure-failure"
mkdir -p "$project/src"
cat >"$project/vix.toml" <<'TOML'
format = 1
[project]
name = "configure-context"
[[targets]]
name = "app"
kind = "executable"
sources = ["src/main.cpp"]
TOML
echo 'int main() { return 0; }' >"$project/src/main.cpp"
if (cd "$project" && CXX="$ROOT/missing-compiler" "$VIX_BIN" run --diagnostics=off) >"$project/stdout" 2>"$project/stderr"; then
  fail "native configure failure unexpectedly succeeded"
fi
test "$(grep -Fc 'error[B0000]:' "$project/stderr")" -eq 1 || fail "native setup failure category or count"
grep -Fq 'missing-compiler' "$project/stderr" || fail "native setup context was discarded"
! grep -Fq 'error[R' "$project/stderr" || fail "native setup was classified as runtime failure"

echo "BuildDiagnosticParityContractTest passed"
