#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/color_cmp.c; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  bash task_support/link-target.sh
  # mktemp may be unavailable in restricted sandboxes; fall back to the
  # build directory (build.sh has already created .task-build).
  output_log=$(mktemp 2>/dev/null || printf '%s/target-output.%s.log' ".task-build" "$$")
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in capture color candidates integration; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
