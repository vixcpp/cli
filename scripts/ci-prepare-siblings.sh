#!/usr/bin/env bash
set -euo pipefail

cli_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
revisions="$cli_root/scripts/ci-sibling-revisions.txt"
destination="${VIX_CI_SIBLINGS_DIR:-$cli_root/..}"
mode="${1:-fetch}"

mkdir -p "$destination"
while read -r module revision; do
  [[ -z "$module" || "$module" == \#* ]] && continue
  revision="${revision%$'\r'}"
  [[ "$module" =~ ^[a-z0-9_]+$ && "$revision" =~ ^[0-9a-f]{40}$ ]] || {
    echo "Invalid sibling revision: $module $revision" >&2
    exit 1
  }
  target="$destination/$module"
  if [[ "$mode" == verify ]]; then
    actual="$(git -C "$target" rev-parse HEAD)"
    [[ "$actual" == "$revision" ]] || {
      echo "$module: expected $revision, found $actual" >&2
      exit 1
    }
    continue
  fi
  [[ "$mode" == fetch ]] || { echo "Expected fetch or verify" >&2; exit 2; }
  [[ ! -e "$target" && ! -L "$target" ]] || {
    echo "Refusing to replace $target" >&2
    exit 1
  }
  git init -q "$target"
  git -C "$target" remote add origin "https://github.com/vixcpp/$module.git"
  git -C "$target" -c advice.detachedHead=false fetch -q --depth 1 origin "$revision"
  git -C "$target" checkout -q --detach FETCH_HEAD
  [[ "$(git -C "$target" rev-parse HEAD)" == "$revision" ]]
  echo "$module $revision"
done < "$revisions"

if [[ "$mode" == fetch ]]; then
  # Async pins the same Asio revision as the validated Vix distribution.
  git -C "$destination/async" submodule update --init --depth 1
  test -f "$destination/async/third_party/asio/include/asio.hpp"
  mkdir -p "$destination/p2p/third_party/asio"
  cp -R "$destination/async/third_party/asio/include" \
    "$destination/p2p/third_party/asio/"
fi
