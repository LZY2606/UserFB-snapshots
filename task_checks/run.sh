#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
temp=$(mktemp -d "${TMPDIR:-/tmp}/task-checks.XXXXXXXX")
trap 'rm -rf "$temp"' EXIT
if [[ "$mode" != baseline && "$mode" != target ]]; then exit 2; fi
fixture="task_checks/$mode.js"
if [[ ! -s "$fixture" ]]; then
  printf 'missing Node fixture: %s\n' "$fixture" >&2
  exit 2
fi
node "$fixture"
