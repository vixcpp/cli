#!/usr/bin/env bash
set -euo pipefail

VIX_BIN="${1:?path to vix executable required}"
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) echo 'NativeCompilerSelectionCliTest skipped (POSIX symlinks required)'; exit 0 ;;
esac
ROOT="$(mktemp -d)"
trap 'rm -rf "$ROOT"' EXIT
export HOME="$ROOT/home"
mkdir -p "$HOME" "$ROOT/project"

cat >"$ROOT/project/vix.toml" <<'TOML'
format = 1
[project]
name = "compiler-selection"
[[targets]]
name = "app"
kind = "executable"
sources = ["main.cpp"]
TOML
printf 'int main() { return 0; }\n' >"$ROOT/project/main.cpp"

compiler="$(command -v c++)"
ln -s "$compiler" "$ROOT/cxx-one"
ln -s "$compiler" "$ROOT/cxx-two"

CXX="$ROOT/cxx-one" "$VIX_BIN" build --dir "$ROOT/project" >"$ROOT/first.out" 2>"$ROOT/first.err"
CXX="$ROOT/cxx-two" "$VIX_BIN" build --dir "$ROOT/project" >"$ROOT/second.out" 2>"$ROOT/second.err"

grep -Fq 'Compiling app' "$ROOT/second.out" || {
  cat "$ROOT/second.out" "$ROOT/second.err" >&2
  echo 'Compiler invocation change reused the prior artifact' >&2
  exit 1
}
mapfile -t contexts < <(find "$ROOT/project/.vix/build" -mindepth 2 -maxdepth 2 -name context.toml -print)
[[ ${#contexts[@]} -eq 2 ]] || {
  echo "Expected two compiler contexts, found ${#contexts[@]}" >&2
  exit 1
}
grep -Flq "compiler = \"$ROOT/cxx-one\"" "${contexts[@]}"
grep -Flq "compiler = \"$ROOT/cxx-two\"" "${contexts[@]}"

echo 'NativeCompilerSelectionCliTest passed'
