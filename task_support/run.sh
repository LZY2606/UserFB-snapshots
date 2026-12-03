#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/reyes.c; fi
mkdir -p .task-build
cc -std=c99 -O2 -I. task_support/baseline.c haloo3d_3d.c haloo3d_ex.c -lm -o .task-build/baseline
if [[ $mode == target ]]; then
  set --; for f in h3d_reyes.c; do if [[ -f $f ]]; then set -- "$@" "$f"; fi; done
cc -std=c99 -O2 -I. tests/reyes.c task_support/driver.c haloo3d_3d.c haloo3d_ex.c "$@" -lm -o .task-build/target
  output_log=$(mktemp -t reyes_run.XXXXXX 2>/dev/null || echo .task-build/reyes_run.log)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in bounds planning exposure; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
