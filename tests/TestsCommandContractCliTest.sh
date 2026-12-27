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
assert_parse_rejected '--ctest cannot be combined' -w --ctest -N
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

NO_TESTS="$ROOT/no-tests"
mkdir -p "$NO_TESTS"
cat >"$NO_TESTS/vix.toml" <<'TOML'
format = 1
[project]
name = "no-tests"
[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]
TOML
printf 'int main() { return 0; }\n' >"$NO_TESTS/main.cpp"
no_tests="$("$VIX_BIN" test --dir "$NO_TESTS" --diagnostics=off)" || fail "empty native test set failed"
grep -Fq 'No tests registered.' <<<"$no_tests" || fail "unregistered native tests were not distinguished"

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
no_match="$("$VIX_BIN" test --dir "$NATIVE_FAILURE" --diagnostics=off unmatched)" ||
  fail "unmatched native test filter failed"
grep -Fq 'No tests matched the selected filter.' <<<"$no_match" ||
  fail "unmatched native tests were not distinguished"
if "$VIX_BIN" test --dir "$NATIVE_FAILURE" --diagnostics=off >"$NATIVE_FAILURE/stdout" 2>"$NATIVE_FAILURE/stderr"; then
  fail "failing native test unexpectedly succeeded"
else
  NATIVE_STATUS=$?
fi
[[ "$NATIVE_STATUS" -eq 1 ]] || fail "native test failure status was not normalized"
[[ "$(grep -Fc 'NATIVE_CTEST_FAILURE_MARKER' "$NATIVE_FAILURE/stdout")" -eq 1 ]] ||
  fail "native CTest output was omitted or duplicated"
[[ "$(grep -Fc 'Finished 0 passed, 1 failed' "$NATIVE_FAILURE/stdout")" -eq 1 ]] ||
  fail "native test failure summary was omitted or duplicated"
! grep -Fq 'NATIVE_CTEST_FAILURE_MARKER' "$NATIVE_FAILURE/stderr" ||
  fail "native test output was repeated on stderr"

# Listing a filtered selection must use canonical names, not CTest banners.
FILTER_LIST="$("$VIX_BIN" test --dir "$PROJECT" --list 'network.')"
[[ "$FILTER_LIST" == "network.alpha" ]] || fail "filtered listing differs from canonical names"
# An unselected broken target must not block a selected native test.
cat >>"$NATIVE_FAILURE/vix.toml" <<'TOML'
[[targets]]
name = "broken"
kind = "executable"
sources = ["broken.cpp"]
[[tests]]
name = "unselected"
target = "broken"
TOML
printf '#error unselected_target_must_not_build\n' >"$NATIVE_FAILURE/broken.cpp"
printf 'int main() { return 0; }\n' >"$NATIVE_FAILURE/main.cpp"
"$VIX_BIN" test --dir "$NATIVE_FAILURE" --diagnostics=off failing >"$ROOT/selected.log" 2>&1 || {
  cat "$ROOT/selected.log" >&2; fail "selected test built an unrelated target";
}
for backend in production engine; do
  if [[ "$backend" == production ]]; then export VIX_NATIVE_ENGINE_PLANNER=0; fi
  if "$VIX_BIN" test --dir "$NATIVE_FAILURE" --diagnostics=off unselected >"$ROOT/compile-$backend.log" 2>&1; then
    fail "$backend native test accepted a failed compilation"
  else
    status=$?
  fi
  [[ "$status" -eq 2 ]] || fail "$backend native Test compilation returned $status instead of 2"
  grep -Fq 'unselected_target_must_not_build' "$ROOT/compile-$backend.log" ||
    fail "$backend native test lost compiler evidence"
  unset VIX_NATIVE_ENGINE_PLANNER
done
"$VIX_BIN" test --dir "$NATIVE_FAILURE" --diagnostics=off no-match >"$ROOT/empty.log" 2>&1 || fail "empty selection built broken target"
! grep -Fq '100% tests passed' "$ROOT/empty.log" || fail "empty selection claimed passed tests"
NATIVE_LIST="$("$VIX_BIN" test --dir "$NATIVE_FAILURE" --diagnostics=off --list failing)"
[[ "$NATIVE_LIST" == "failing" ]] || fail "native listing executed backend or changed canonical name"
if "$VIX_BIN" test --dir "$NATIVE_FAILURE" --diagnostics=off unselected >"$ROOT/compile.stdout" 2>"$ROOT/compile.stderr"; then
  fail "broken selected target unexpectedly compiled"
fi
grep -Fq 'error[C2005]' "$ROOT/compile.stderr" || fail "native compilation lost the explicit preprocessor error identity"
! grep -Fq 'unselected_target_must_not_build' "$ROOT/compile.stdout" || fail "compiler evidence leaked to test stdout"
cat >>"$PROJECT/CMakeLists.txt" <<'CMAKE'
add_test(NAME late.case COMMAND ${CMAKE_COMMAND} -E touch "${CMAKE_SOURCE_DIR}/late-ran")
CMAKE
if "$VIX_BIN" test --dir "$PROJECT" --fail-fast >"$ROOT/fast.stdout" 2>"$ROOT/fast.stderr"; then fail "fail-fast lost failing status"; fi
[[ ! -e "$PROJECT/late-ran" ]] || fail "fail-fast executed a later test"
cat >>"$PROJECT/CMakeLists.txt" <<'CMAKE'
add_test(NAME skipped.case COMMAND failure_fixture)
set_tests_properties(skipped.case PROPERTIES SKIP_RETURN_CODE 23)
CMAKE
"$VIX_BIN" test --dir "$PROJECT" skipped.case >"$ROOT/skipped.stdout" 2>"$ROOT/skipped.stderr" || fail "backend skip status changed"
grep -Fq 'Skipped' "$ROOT/skipped.stdout" || fail "backend skip classification lost"
! grep -Fq 'error[' "$ROOT/skipped.stderr" || fail "skipped test became a Vix failure"
echo "TestsCommandContractCliTest passed"
