#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/irq_replay.c; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  cc -std=gnu11 -O1 -I . -I include task_support/driver.c tests/irq_replay.c *.c -o .task-build/target
  # Keep the captured log inside the build directory so the run works in
  # sandboxes where the system mktemp temp directory is not writable.
  output_log=.task-build/target-run.log
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in queue windows rep lifecycle; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
