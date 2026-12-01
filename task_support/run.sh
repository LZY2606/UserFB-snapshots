#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_tests/markov.cpp; fi
if [[ $mode == baseline ]]; then bash task_support/build.sh baseline; fi
if [[ $mode == target ]]; then
  bash task_support/build.sh target
  # Bare mktemp uses the platform user temp dir (blocked in some sandboxes);
  # fall back to a repo-local log so the prescribed checks still run unchanged.
  output_log=$(mktemp 2>/dev/null || mktemp "$PWD/.task-build/target-log.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in kernel flights transport; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline; else bash task_support/build.sh baseline; .task-build/baseline; fi
