#!/usr/bin/env bash
set -Eeuo pipefail

VIX_BIN="${1:?vix binary required}"
ROOT="$(mktemp -d)"
SCENARIO=setup
OWNER_SUBSHELL=${BASH_SUBSHELL:-0}
on_error() {
  printf 'scenario=%s line=%s status=%s assertion=%s\n' "$SCENARIO" "$2" "$1" "$3" >>"$ROOT/failure.txt"
}
finish() {
  local status=$?
  [[ "${BASH_SUBSHELL:-0}" == "$OWNER_SUBSHELL" ]] || return "$status"
  if [[ "$status" == 0 ]]; then
    rm -rf "$ROOT"
  else
    printf 'Sanitizer fixture failed: scenario=%s status=%s artifacts=%s\n' "$SCENARIO" "$status" "$ROOT" >&2
    for capture in "$ROOT/failure.txt" "$ROOT/"*.status "$ROOT/"*.stdout "$ROOT/"*.stderr; do
      [[ -f "$capture" ]] || continue
      printf '\n--- %s (last 65536 bytes) ---\n' "$capture" >&2
      tail -c 65536 "$capture" >&2
    done
    # Retain full local evidence. Do not upload child reports automatically.
  fi
}
trap 'on_error "$?" "$LINENO" "$BASH_COMMAND"' ERR
trap finish EXIT
mkdir -p "$ROOT/home"
mkdir -p "$ROOT/cache" "$ROOT/config" "$ROOT/data"

run_isolated()
{
  local child_status=0
  env HOME="$ROOT/home" \
    XDG_CACHE_HOME="$ROOT/cache" \
    XDG_CONFIG_HOME="$ROOT/config" \
    XDG_DATA_HOME="$ROOT/data" \
    "$VIX_BIN" run "$@" || child_status=$?
  printf '%s\n' "$child_status" >"$ROOT/$SCENARIO.status"
  return "$child_status"
}

cat >"$ROOT/healthy.cpp" <<'CPP'
#include <iostream>
int main() {
  std::cout << "VIX_AUTO_DIAGNOSTIC_STDOUT_MARKER\n";
  std::cerr << "VIX_AUTO_DIAGNOSTIC_STDERR_MARKER\n";
  return 0;
}
CPP

SCENARIO=healthy
if ! (
  cd "$ROOT"
  run_isolated healthy.cpp
) >"$ROOT/healthy.stdout" 2>"$ROOT/healthy.stderr"; then
  cat "$ROOT/healthy.stdout" "$ROOT/healthy.stderr" >&2
  echo "healthy default-diagnostic run unexpectedly failed" >&2
  exit 1
fi

for marker in VIX_AUTO_DIAGNOSTIC_STDOUT_MARKER VIX_AUTO_DIAGNOSTIC_STDERR_MARKER; do
  if ! grep -Fq "$marker" "$ROOT/healthy.stdout" "$ROOT/healthy.stderr"; then
    cat "$ROOT/healthy.stdout" "$ROOT/healthy.stderr" >&2
    echo "default-diagnostic run did not visibly preserve $marker" >&2
    exit 1
  fi
  count="$(grep -hFo "$marker" "$ROOT/healthy.stdout" "$ROOT/healthy.stderr" | wc -l)"
  if [[ "$count" -ne 1 ]]; then
    cat "$ROOT/healthy.stdout" "$ROOT/healthy.stderr" >&2
    echo "default-diagnostic run replayed $marker $count times" >&2
    exit 1
  fi
done

cat >"$ROOT/fake_sanitizer.cpp" <<'CPP'
#include <cstdio>
int main() {
  std::puts("fake.cpp:3:59: runtime error: signed integer overflow");
  std::fprintf(stderr, "ERROR: AddressSanitizer: heap-use-after-free\n");
  std::fprintf(stderr, "fake.cpp:3:59: runtime error: store to null pointer of type int\n");
  return 7;
}
CPP
SCENARIO=fake-sanitizer
if (
  cd "$ROOT"
  NO_COLOR=1 run_isolated fake_sanitizer.cpp
) >"$ROOT/fake.stdout" 2>"$ROOT/fake.stderr"; then
  echo "fake sanitizer fixture unexpectedly succeeded" >&2
  exit 1
else
  status=$?
fi
[[ "$status" -eq 7 ]] || { echo "fake fixture exit status changed: $status" >&2; exit 1; }
grep -Fq 'fake.cpp:3:59: runtime error: signed integer overflow' "$ROOT/fake.stdout" ||
  { echo "fake stdout was lost" >&2; exit 1; }
grep -Fq 'ERROR: AddressSanitizer: heap-use-after-free' "$ROOT/fake.stderr" ||
  { echo "fake stderr was lost" >&2; exit 1; }
grep -Fq 'fake.cpp:3:59: runtime error: store to null pointer' "$ROOT/fake.stderr" ||
  { echo "fake UBSan-shaped stderr was lost" >&2; exit 1; }
! grep -Fq 'AddressSanitizer' "$ROOT/fake.stdout" ||
  { echo "fake stderr moved to stdout" >&2; exit 1; }
! grep -Fq 'signed integer overflow' "$ROOT/fake.stderr" ||
  { echo "fake stdout moved to stderr" >&2; exit 1; }
! grep -Eq 'error\[R[0-9]+\]|runtime error: use-after-free' "$ROOT/fake.stderr" ||
  { echo "uncorroborated output received a Vix sanitizer diagnosis" >&2; exit 1; }
grep -Fq 'program exited with status 7' "$ROOT/fake.stderr" ||
  { echo "program exit status was not reported" >&2; exit 1; }

cat >"$ROOT/use_after_free.cpp" <<'CPP'
int main() {
  int *p = new int(42);
  delete p;
  return *p;
}
CPP

SCENARIO=use-after-free
if (
  cd "$ROOT"
  run_isolated use_after_free.cpp
) >"$ROOT/uaf.stdout" 2>"$ROOT/uaf.stderr"; then
  cat "$ROOT/uaf.stdout" "$ROOT/uaf.stderr" >&2
  echo "default-diagnostic use-after-free unexpectedly succeeded" >&2
  exit 1
fi

if ! grep -Fq 'use of freed heap memory' "$ROOT/uaf.stdout" "$ROOT/uaf.stderr"; then
  cat "$ROOT/uaf.stdout" "$ROOT/uaf.stderr" >&2
  echo "default run did not report the use-after-free" >&2
  exit 1
fi

if ! grep -Eq 'use_after_free\.cpp:[0-9]+' "$ROOT/uaf.stdout" "$ROOT/uaf.stderr"; then
  cat "$ROOT/uaf.stdout" "$ROOT/uaf.stderr" >&2
  echo "default run diagnostic omitted the source location" >&2
  exit 1
fi

# Only the owned executable's private report may produce this semantic code.
grep -Fq 'error[R1004]' "$ROOT/uaf.stderr" ||
  { cat "$ROOT/uaf.stderr" >&2; echo 'owned ASan report was not adapted' >&2; exit 1; }
grep -Fq 'related (deallocation)' "$ROOT/uaf.stderr" ||
  { echo 'ASan deallocation role missing' >&2; exit 1; }
grep -Fq 'related (allocation)' "$ROOT/uaf.stderr" ||
  { echo 'ASan allocation role missing' >&2; exit 1; }

# Explicit fixture toolchain selects recovery; the production compiler command
# intentionally defaults to -fno-sanitize-recover=all and is unchanged.
REAL_CXX="$(command -v c++)"
cat >"$ROOT/recovering-cxx" <<SH
#!/usr/bin/env bash
exec "$REAL_CXX" "\$@" -fsanitize-recover=undefined
SH
chmod +x "$ROOT/recovering-cxx"
cat >"$ROOT/recovering.cpp" <<'CPP'
#include <climits>
#include <cstdio>
int main() {
  volatile int value = INT_MAX;
  volatile int first = value + 1;
  volatile int second = value + 2;
  std::printf("recovered %d %d\n", first, second);
}
CPP
SCENARIO=recovering
(
  cd "$ROOT"
  CXX="$ROOT/recovering-cxx" UBSAN_OPTIONS=halt_on_error=0:print_stacktrace=1 NO_COLOR=1 run_isolated recovering.cpp --ubsan
) >"$ROOT/recovering.stdout" 2>"$ROOT/recovering.stderr"
[[ "$(grep -c 'error\[R2001\]' "$ROOT/recovering.stderr")" == 2 ]] ||
  { cat "$ROOT/recovering.stderr" >&2; echo 'recovering findings lost or duplicated' >&2; exit 1; }
grep -Fq 'recovered ' "$ROOT/recovering.stdout" ||
  { echo 'successful recovering program output lost' >&2; exit 1; }

cat >"$ROOT/ownership.cpp" <<'CPP'
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
int main(int argc, char **argv) {
  std::string line;
  std::getline(std::cin, line);
  std::cout << argc << '|' << argv[1] << '|' << line << '|'
            << std::filesystem::current_path().filename().string() << '\n';
  std::fputs("owned-stderr\n", stderr);
}
CPP
mkdir -p "$ROOT/runtime"
SCENARIO=ownership
(
  cd "$ROOT"
  printf 'owned-input\n' | run_isolated ownership.cpp --cwd "$ROOT/runtime" -- 'argument $HOME ; with spaces'
) >"$ROOT/ownership.stdout" 2>"$ROOT/ownership.stderr"
grep -Fq '2|argument $HOME ; with spaces|owned-input|runtime' "$ROOT/ownership.stdout"
grep -Fq 'owned-stderr' "$ROOT/ownership.stderr"
! grep -Fq 'owned-stderr' "$ROOT/ownership.stdout"

# A local compiled dependency selects the existing CMake-backed script route.
# The dependency is entirely local: no registry or network access is needed.
FALLBACK="$ROOT/fallback"
mkdir -p "$FALLBACK/.vix/deps/fixture.dep/include/fixture"
printf '#pragma once\n' >"$FALLBACK/.vix/deps/fixture.dep/include/fixture/dep.hpp"
cat >"$FALLBACK/vix.lock" <<'JSON'
{"dependencies":[{"id":"fixture/dep","header_only":false,"include_roots":["include"]}]}
JSON
cat >"$FALLBACK/.vix/vix_deps.cmake" <<'CMAKE'
add_library(vix_deps INTERFACE)
add_library(vix::deps ALIAS vix_deps)
target_include_directories(vix_deps INTERFACE "${CMAKE_CURRENT_LIST_DIR}/deps/fixture.dep/include")
CMAKE
for fixture in use_after_free fake_sanitizer ownership; do
  { printf '#include <fixture/dep.hpp>\n'; cat "$ROOT/$fixture.cpp"; } >"$FALLBACK/$fixture.cpp"
done
SCENARIO=fallback-ownership
(
  cd "$FALLBACK"
  printf 'owned-input\n' | run_isolated ownership.cpp --cwd "$ROOT/runtime" -- 'argument $HOME ; with spaces'
) >"$ROOT/fallback.stdout" 2>"$ROOT/fallback.stderr"
grep -Fq '2|argument $HOME ; with spaces|owned-input|runtime' "$ROOT/fallback.stdout"
grep -Fq 'owned-stderr' "$ROOT/fallback.stderr"
! grep -Fq 'owned-stderr' "$ROOT/fallback.stdout"
for fixture in use_after_free fake_sanitizer; do
  SCENARIO="fallback-$fixture"
  if (cd "$FALLBACK"; NO_COLOR=1 run_isolated "$fixture.cpp") \
      >"$ROOT/fallback-$fixture.stdout" 2>"$ROOT/fallback-$fixture.stderr"; then
    echo "CMake-backed $fixture unexpectedly succeeded" >&2; exit 1
  else
    status=$?
  fi
  if [[ "$fixture" == use_after_free ]]; then
    [[ "$(grep -c 'error\[R1004\]' "$ROOT/fallback-$fixture.stderr")" == 1 ]]
    grep -Fq 'related (allocation)' "$ROOT/fallback-$fixture.stderr"
    grep -Fq 'related (deallocation)' "$ROOT/fallback-$fixture.stderr"
  else
    [[ "$status" == 7 ]]
    grep -Fq 'fake.cpp:3:59' "$ROOT/fallback-$fixture.stdout"
    grep -Fq 'ERROR: AddressSanitizer' "$ROOT/fallback-$fixture.stderr"
    ! grep -Eq 'error\[R000[123]\]' "$ROOT/fallback-$fixture.stderr"
  fi
done

! grep -Eq 'ERROR: AddressSanitizer|Shadow bytes|SUMMARY: AddressSanitizer' "$ROOT/uaf.stderr"
SCENARIO=verbose-use-after-free
if (cd "$ROOT"; run_isolated use_after_free.cpp --verbose) >"$ROOT/verbose.stdout" 2>"$ROOT/verbose.stderr"; then
  echo 'verbose UAF unexpectedly succeeded' >&2; exit 1
fi
grep -Fq 'ERROR: AddressSanitizer' "$ROOT/verbose.stderr"
[[ "$(grep -c 'error\[R1004\]' "$ROOT/verbose.stderr")" == 1 ]]

# Native projects must use the same owned-child evidence and presentation path.
for fixture in use_after_free fake_sanitizer recovering ownership; do
  SCENARIO="native-$fixture"
  NATIVE="$ROOT/native-$fixture"
  mkdir -p "$NATIVE"
  cp "$ROOT/$fixture.cpp" "$NATIVE/main.cpp"
  cat >"$NATIVE/vix.toml" <<'TOML'
format = 1
[project]
name = "native-runtime-diagnostics"
cxx-standard = "c++20"
[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]
TOML
  case "$fixture" in
    ownership)
      (cd "$NATIVE"; printf 'owned-input\n' | run_isolated --cwd "$ROOT/runtime" -- 'argument $HOME ; with spaces') \
        >"$ROOT/native-$fixture.stdout" 2>"$ROOT/native-$fixture.stderr"
      grep -Fq '2|argument $HOME ; with spaces|owned-input|runtime' "$ROOT/native-$fixture.stdout"
      grep -Fq 'owned-stderr' "$ROOT/native-$fixture.stderr"
      ! grep -Fq 'owned-stderr' "$ROOT/native-$fixture.stdout"
      ;;
    recovering)
      (cd "$NATIVE"; CXX="$ROOT/recovering-cxx" UBSAN_OPTIONS=halt_on_error=0:print_stacktrace=1 run_isolated --ubsan) \
        >"$ROOT/native-$fixture.stdout" 2>"$ROOT/native-$fixture.stderr"
      [[ "$(grep -c 'error\[R2001\]' "$ROOT/native-$fixture.stderr")" == 2 ]]
      grep -Fq 'recovered ' "$ROOT/native-$fixture.stdout"
      ;;
    *)
      if (cd "$NATIVE"; run_isolated --asan) >"$ROOT/native-$fixture.stdout" 2>"$ROOT/native-$fixture.stderr"; then
        echo "native $fixture unexpectedly succeeded" >&2; exit 1
      else status=$?; fi
      if [[ "$fixture" == use_after_free ]]; then
        [[ "$(grep -c 'error\[R1004\]' "$ROOT/native-$fixture.stderr")" == 1 ]]
        ! grep -Fq 'ERROR: AddressSanitizer' "$ROOT/native-$fixture.stderr"
        grep -Fq 'related (deallocation)' "$ROOT/native-$fixture.stderr"
      else
        [[ "$status" == 7 ]]
        grep -Fq 'fake.cpp:3:59' "$ROOT/native-$fixture.stdout"
        grep -Fq 'ERROR: AddressSanitizer' "$ROOT/native-$fixture.stderr"
        ! grep -Eq 'error\[R[0-9]+\]' "$ROOT/native-$fixture.stderr"
        grep -Fq 'program exited with status 7' "$ROOT/native-$fixture.stderr"
      fi
      ;;
  esac
done
