#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s test/strict_packet_test.c; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  cc -std=c99 -O1 -I. -Iinclude -Ilib -Ivendor/ogg/include task_support/driver.c test/strict_packet_test.c .task-build/libcodec.a -lm -o .task-build/target
cc -std=c99 -O1 -Iinclude -Ivendor/ogg/include examples/strict_packet.c .task-build/libcodec.a -lm -o .task-build/strict-example
.task-build/strict-example
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in Header Payload Transaction; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
