#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
export NODE_NO_WARNINGS=1
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s tests/overloaded_callbacks.mjs
  # Each process imports editable production modules; no checked-in build bundle is loaded.
  node --loader ./task_support/loader.mjs task_support/consumer.mjs
  # Prefer an explicit template under the writable build dir; fall back to the
  # default temp location when that is unavailable.
  output_log=$(mktemp .task-build/run.XXXXXX 2>/dev/null || mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  node --loader ./task_support/loader.mjs task_support/run_tests.mjs tests/overloaded_callbacks.mjs >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in signatures linkage compat; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
elif [[ $mode != baseline ]]; then
  exit 2
fi
node --loader ./task_support/loader.mjs task_support/baseline.mjs
