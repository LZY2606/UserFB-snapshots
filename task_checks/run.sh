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
cmake -S . -B "$temp/build" -DBUILD_TESTS=OFF -DBUILD_EXAMPLES=OFF -DINSTALL_PROJECT=OFF
cmake --build "$temp/build" -j 3
# The review driver supplies main() and task_check(). Link with the real compiler so this works both
# standalone and under task_review/run.sh (whose wrapper normally attaches the driver itself).
host_cc=${TASK_REVIEW_CC:-cc}
"$host_cc" -I . -I "$temp/build" "$fixture" "$(find "$temp/build" -name libminiz.a -print -quit)" task_review/driver.c -o "$temp/run"
"$temp/run"
