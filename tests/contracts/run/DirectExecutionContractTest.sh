#!/usr/bin/env bash
set -euo pipefail

VIX_BIN="${1:?vix binary required}"
ROOT="$(mktemp -d)"
trap 'rm -rf "$ROOT"' EXIT
export HOME="$ROOT/home"
mkdir -p "$HOME" "$ROOT/app"

fail() { echo "DirectExecutionContractTest: $*" >&2; exit 1; }
expect_rejected() {
  local status
  set +e
  "$VIX_BIN" "$@" >"$ROOT/out" 2>"$ROOT/err"
  status=$?
  set -e
  [[ $status -eq 2 ]] || { cat "$ROOT/err" >&2; fail "expected argument error for $* (exit $status)"; }
}

cat >"$ROOT/main.cpp" <<'CPP'
#include <cstdlib>
#include <iostream>
#ifndef VALUE
#define VALUE 0
#endif
int main(int argc, char **argv)
{
  std::cout << "value=" << VALUE << " env="
            << (std::getenv("VIX_DIRECT_TEST") ? std::getenv("VIX_DIRECT_TEST") : "")
            << " argc=" << argc << " arg=" << (argc > 1 ? argv[1] : "") << '\n';
}
CPP

VIX_DIRECT_TEST=inherited "$VIX_BIN" "$ROOT/main.cpp" --diagnostics=off \
  -c=-DVALUE=9 -l=-lm -- --release >"$ROOT/out" 2>"$ROOT/err" || {
  cat "$ROOT/err" >&2; fail 'direct source execution failed';
}
grep -Fq 'value=9 env=inherited argc=2 arg=--release' "$ROOT/out" ||
  fail 'compiler/linker forwarding, inherited environment or program tail was lost'

expect_rejected "$ROOT/main.cpp" --diagnostics=off -m=-DTEST=ON
grep -Fq 'external CMake' "$ROOT/err" || fail 'incompatible CMake argument was not diagnosed'
expect_rejected "$ROOT/main.cpp" --diagnostics=off -c=
expect_rejected "$ROOT/main.cpp" --diagnostics=off -r --quiet --verbose
expect_rejected build "$ROOT/main.cpp" -m=-DTEST=ON

set +e
"$VIX_BIN" "$ROOT/app/" >"$ROOT/out" 2>"$ROOT/err"
status=$?
set -e
[[ $status -ne 0 ]] && grep -Fq 'unrecognized subcommand' "$ROOT/err" ||
  fail 'a directory was accepted as a direct source path'

set +e
"$VIX_BIN" not-a-command >"$ROOT/out" 2>"$ROOT/err"
status=$?
set -e
[[ $status -ne 0 ]] && grep -Fq 'unrecognized subcommand' "$ROOT/err" ||
  fail 'unknown command was not diagnosed'

echo 'DirectExecutionContractTest passed'
