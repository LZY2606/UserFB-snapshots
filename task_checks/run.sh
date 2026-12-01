#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
temp=$(mktemp -d)
trap 'rm -rf "$temp"' EXIT
if [[ "$mode" != baseline && "$mode" != target ]]; then exit 2; fi
fixture="task_checks/$mode.cpp"
if [[ ! -s "$fixture" ]]; then
  printf 'missing native fixture: %s\n' "$fixture" >&2
  exit 2
fi
cmake -S . -B "$temp/build" -DSIMDJSON_DEVELOPER_MODE=OFF -DBUILD_SHARED_LIBS=OFF
cmake --build "$temp/build" -j 4
c++ -std=c++17 -I include "$fixture" "$(find "$temp/build" -name libsimdjson.a -print -quit)" -pthread -o "$temp/run"
"$temp/run"
