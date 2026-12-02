#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
temp=$(mktemp -d)
trap 'rm -rf "$temp"' EXIT
if [[ "$mode" != baseline && "$mode" != target ]]; then exit 2; fi
fixture="task_checks/$mode.c"
if [[ ! -s "$fixture" ]]; then
  printf 'missing native fixture: %s\n' "$fixture" >&2
  exit 2
fi
sh autogen.sh -b -s
top="$PWD"
(cd "$temp" && "$top/configure" --disable-shared --enable-static --disable-dependency-tracking && make -j 4 -C src/libsodium)
cc -I "$top/src/libsodium/include" -I "$top/src/libsodium/include/sodium" -I "$temp/src/libsodium/include" "$fixture" "$temp/src/libsodium/.libs/libsodium.a" -pthread -o "$temp/run"
"$temp/run"
