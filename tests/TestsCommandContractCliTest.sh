#!/usr/bin/env bash
set -euo pipefail

VIX_BIN="${1:?path to vix executable required}"
ROOT="$(mktemp -d)"
trap 'rm -rf "$ROOT"' EXIT
export HOME="$ROOT/home"
export XDG_CACHE_HOME="$ROOT/cache"
export XDG_CONFIG_HOME="$ROOT/config"
export XDG_DATA_HOME="$ROOT/data"
mkdir -p "$HOME" "$XDG_CACHE_HOME" "$XDG_CONFIG_HOME" "$XDG_DATA_HOME"

fail() { echo "TestsCommandContractCliTest: $*" >&2; exit 1; }

PROJECT="$ROOT/cmake-project"
mkdir -p "$PROJECT"
cat >"$PROJECT/CMakeLists.txt" <<'CMAKE'
cmake_minimum_required(VERSION 3.20)
project(cli_i3_test_contract LANGUAGES CXX)
include(CTest)
add_executable(test_fixture main.cpp)
add_test(NAME network.alpha COMMAND test_fixture)
set_tests_properties(network.alpha PROPERTIES LABELS "integration")
add_test(NAME networkXalpha COMMAND test_fixture)
add_test(NAME Network.alpha COMMAND test_fixture)
add_executable(failure_fixture failure.cpp)
add_test(NAME failure.case COMMAND failure_fixture)
CMAKE
cat >"$PROJECT/main.cpp" <<'CPP'
int main() { return 0; }
CPP
cat >"$PROJECT/failure.cpp" <<'CPP'
#include <iostream>
int main() { std::cout << "CTEST_FAILURE_MARKER\n"; return 23; }
CPP

FILTER_OUT="$("$VIX_BIN" test --dir "$PROJECT" 'network.')" || fail "literal test filter failed"
grep -Fq 'network.alpha' <<<"$FILTER_OUT" || fail "literal filter omitted matching registration"
if grep -Fq 'networkXalpha' <<<"$FILTER_OUT"; then fail "filter treated dot as a regex wildcard"; fi
if grep -Fq 'Network.alpha' <<<"$FILTER_OUT"; then fail "filter was not case-sensitive"; fi
if grep -Eiq 'ninja:|no work to do|Building CXX object|Linking CXX|Configuring done|Generating done|cmake --build' <<<"$FILTER_OUT"; then
  fail "successful external test build exposed backend chatter"
fi

LIST_OUT="$("$VIX_BIN" test --dir "$PROJECT" --list)" || fail "--list failed"
for test_name in network.alpha networkXalpha Network.alpha; do
  grep -Fq "$test_name" <<<"$LIST_OUT" || fail "--list omitted registered test: $test_name"
done
if grep -Fq '100% tests passed' <<<"$LIST_OUT"; then
  fail "--list ran tests instead of listing registrations"
fi

CTEST_OUT="$("$VIX_BIN" test --dir "$PROJECT" --ctest -L integration -N)" || fail "terminal CTest forwarding failed"
grep -Fq 'network.alpha' <<<"$CTEST_OUT" || fail "CTest label argument was not forwarded"
if grep -Fq 'networkXalpha' <<<"$CTEST_OUT"; then fail "CTest label filter was not applied"; fi

if CTEST_FAILURE_OUT="$("$VIX_BIN" test --dir "$PROJECT" --ctest -R '^failure\.case$' 2>&1)"; then
  fail "failing CTest case unexpectedly succeeded through --ctest"
else
  CTEST_FAILURE_STATUS=$?
fi
[[ "$CTEST_FAILURE_STATUS" -ne 0 ]] || fail "failing CTest case lost its non-zero exit status"
grep -Fq 'CTEST_FAILURE_MARKER' <<<"$CTEST_FAILURE_OUT" ||
  fail "--ctest did not preserve failing test output"

for mode in selected forwarded; do
  args=(test --dir "$PROJECT")
  if [[ "$mode" == forwarded ]]; then args+=(--ctest -R '^failure\.case$');
  else args+=(failure.case); fi
  if NO_COLOR=1 "$VIX_BIN" "${args[@]}" >"$ROOT/$mode.stdout" 2>"$ROOT/$mode.stderr"; then
    fail "external failure unexpectedly succeeded"
  else status=$?; fi
  [[ "$status" -eq 8 ]] || fail "CTest status changed: $status"
  [[ "$(grep -Fc 'CTEST_FAILURE_MARKER' "$ROOT/$mode.stdout")" -eq 1 ]] || fail "external output duplicated"
  [[ "$(grep -Fc 'error[R0000]: external tests exited with status 8' "$ROOT/$mode.stderr")" -eq 1 ]] || fail "external semantic summary missing"
  ! grep -Fq 'CTEST_FAILURE_MARKER' "$ROOT/$mode.stderr" || fail "external output replayed on stderr"
done

assert_parse_rejected() {
  local expected="$1"
  shift
  local output status
  if output="$("$VIX_BIN" test "$@" 2>&1)"; then
    fail "invalid test syntax was accepted: $*"
  else
    status=$?
  fi
  [[ "$status" -eq 2 ]] || fail "invalid syntax returned $status instead of 2: $*"
  grep -Fq -- "$expected" <<<"$output" || fail "missing parse diagnostic for: $*"
}

assert_parse_rejected '--ctest cannot be combined' filter --ctest -N
assert_parse_rejected '--ctest cannot be combined' --list --ctest -N
assert_parse_rejected '--ctest cannot be combined' --watch --ctest -N
assert_parse_rejected '--ctest cannot be combined' --fail-fast --ctest -N
assert_parse_rejected 'Diagnostic options cannot be combined' --san --ctest -N

NATIVE="$ROOT/native-project"
mkdir -p "$NATIVE"
: >"$NATIVE/vix.toml"
if output="$("$VIX_BIN" test --dir "$NATIVE" --ctest -N 2>&1)"; then
  fail "terminal CTest mode was accepted for a native Vix project"
fi
grep -Fq -- '--ctest is available only for external CMake projects.' <<<"$output" ||
  fail "native CTest rejection was not clear"

NATIVE_FAILURE="$ROOT/native-failure"
mkdir -p "$NATIVE_FAILURE"
cat >"$NATIVE_FAILURE/vix.toml" <<'TOML'
format = 1
[project]
name = "native-test-failure"
[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]
[[tests]]
name = "failing"
target = "app"
TOML
cat >"$NATIVE_FAILURE/main.cpp" <<'CPP'
#include <iostream>
int main() { std::cout << "NATIVE_CTEST_FAILURE_MARKER\n"; return 23; }
CPP
if "$VIX_BIN" test --dir "$NATIVE_FAILURE" >"$NATIVE_FAILURE/stdout" 2>"$NATIVE_FAILURE/stderr"; then
  fail "failing native CTest unexpectedly succeeded"
else
  NATIVE_STATUS=$?
fi
[[ "$NATIVE_STATUS" -ne 0 ]] || fail "native CTest exit status was lost"
[[ "$(grep -Fc 'NATIVE_CTEST_FAILURE_MARKER' "$NATIVE_FAILURE/stdout")" -eq 1 ]] ||
  fail "native CTest output was omitted or duplicated"
[[ "$(grep -Fc 'error[R0000]:' "$NATIVE_FAILURE/stderr")" -eq 1 ]] ||
  fail "native CTest failure summary was omitted or duplicated"
! grep -Fq 'NATIVE_CTEST_FAILURE_MARKER' "$NATIVE_FAILURE/stderr" ||
  fail "native CTest output was repeated on stderr"

echo "TestsCommandContractCliTest passed"
