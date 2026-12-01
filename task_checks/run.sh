#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
temp=$(mktemp -d 2>/dev/null) || temp=""
if [ -z "${temp:-}" ]; then
  # Fallback for sandboxes where the platform temp directory is not writable.
  temp="$PWD/.task-check-tmp.$$"
  mkdir -p "$temp"
fi
trap 'rm -rf "$temp"' EXIT
if [[ "$mode" != baseline && "$mode" != target ]]; then exit 2; fi
fixture="task_checks/$mode.c"
if [[ ! -s "$fixture" ]]; then
  printf 'missing native fixture: %s\n' "$fixture" >&2
  exit 2
fi
cmake -S . -B "$temp/build" -DBUILD_TESTING=OFF -DBUILD_SHARED_LIBS=OFF
cmake --build "$temp/build" -j 4
cc ${CFLAGS:-} -I . "$fixture" "$(find "$temp/build" -name libtommath.a -print -quit)" -o "$temp/run"
"$temp/run"
