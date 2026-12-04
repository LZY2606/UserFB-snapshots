#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s test/opus_repacket_target.c; fi
mkdir -p .task-build
cc -std=c11 -O2 -Iinclude src/nestegg.c task_support/baseline.c -o .task-build/baseline
if [[ $mode == target ]]; then
  cc -std=c11 -O2 -Iinclude -I. src/nestegg.c src/nestegg_opus.c task_support/driver.c task_support/api_contract.c test/opus_repacket_target.c -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in framing windows streaming; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
