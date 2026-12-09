#!/usr/bin/env bash
# Standalone compilation reuses correct dependency freshness, not public cache knobs.
set -euo pipefail
VIX_BIN="${1:?vix binary required}"
ROOT="$(mktemp -d)"; trap 'rm -rf "$ROOT"' EXIT
export HOME="$ROOT/home"; mkdir -p "$HOME" "$ROOT/include"
normalize_pty_output() {
  local normalized="${1//$'\r\n'/$'\n'}"
  printf '%s' "${normalized%$'\r'}"
}
cat >"$ROOT/include/value.hpp" <<'CPP'
#pragma once
inline int value() { return 1; }
CPP
cat >"$ROOT/main.cpp" <<'CPP'
#include <iostream>
#include "value.hpp"
int main() { std::cout << value() << '\n'; }
CPP
run() { "$VIX_BIN" run "$ROOT/main.cpp" --diagnostics=off --compiler-arg="-I$ROOT/include"; }
out="$(normalize_pty_output "$(run)")"
grep -Fxq '1' <<<"$out" || { printf 'First run output: %q\n' "$out" >&2; echo 'initial standalone build output mismatch' >&2; exit 1; }
out="$(normalize_pty_output "$(run)")"
grep -Fxq '1' <<<"$out" || { printf 'No-op run output: %q\n' "$out" >&2; echo 'unchanged standalone run output mismatch' >&2; exit 1; }
cat >"$ROOT/include/value.hpp" <<'CPP'
#pragma once
inline int value() { return 7; }
CPP
out="$(normalize_pty_output "$(run)")"
grep -Fxq '7' <<<"$out" || {
  printf 'Header-change run output: %q\n' "$out" >&2
  echo 'changed header yielded stale executable' >&2
  exit 1
}
cat >"$ROOT/include/value.hpp" <<'CPP'
#pragma once
#ifdef USE_ALT
#include "alt.hpp"
#else
#include "nested.hpp"
#endif
inline int value() { return selected(); }
CPP
cat >"$ROOT/include/nested.hpp" <<'CPP'
#pragma once
inline int selected() { return 7; }
CPP
cat >"$ROOT/include/alt.hpp" <<'CPP'
#pragma once
inline int selected() { return 11; }
CPP
run_alt() { "$VIX_BIN" run "$ROOT/main.cpp" --diagnostics=off --compiler-arg="-I$ROOT/include" -c=-DUSE_ALT; }
out="$(normalize_pty_output "$(run_alt)")"
grep -Fxq '11' <<<"$out" || { echo 'macro-dependent include selected the wrong artifact' >&2; exit 1; }
cat >"$ROOT/include/alt.hpp" <<'CPP'
#pragma once
inline int selected() { return 12; }
CPP
out="$(normalize_pty_output "$(run_alt)")"
grep -Fxq '12' <<<"$out" || { echo 'macro-dependent transitive header stayed stale' >&2; exit 1; }
out="$(normalize_pty_output "$(run)")"
grep -Fxq '7' <<<"$out" || { echo 'base configuration lost its distinct artifact' >&2; exit 1; }
mv "$ROOT/include/nested.hpp" "$ROOT/include/renamed.hpp"
if run >"$ROOT/missing.out" 2>"$ROOT/missing.err"; then
  echo 'removed included header reused stale artifact' >&2; exit 1
fi
grep -Fq 'nested.hpp' "$ROOT/missing.err" || { echo 'missing-header evidence absent' >&2; exit 1; }
mv "$ROOT/include/renamed.hpp" "$ROOT/include/nested.hpp"
out="$(normalize_pty_output "$(run)")"
grep -Fxq '7' <<<"$out" || { echo 'restored header did not recover build' >&2; exit 1; }
find "$HOME/.vix/cache/scripts" -name dependencies.d -type f -print -quit | grep -q . || {
  echo 'direct compiler did not retain a dependency file' >&2; exit 1;
}
for option in --trace-cache --no-cache --compiler-fingerprint=fast; do
  if "$VIX_BIN" run "$ROOT/main.cpp" "$option" >/dev/null 2>&1; then
    echo "retired cache control accepted: $option" >&2; exit 1
  fi
done
echo "RunCacheContractTest passed"
