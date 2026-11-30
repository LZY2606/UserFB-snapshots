#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/stream_output.c; fi
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  test -s examples/stream_output.c
cc -std=c99 -O1 -Werror=implicit-function-declaration -Ilibtwolame task_support/api_consumer.c .task-build/libtwolame.a -lm -o .task-build/api_consumer
.task-build/api_consumer
cc -std=c99 -O1 -I. -Ilibtwolame tests/stream_output.c task_support/driver.c .task-build/libtwolame.a -lm -o .task-build/target
cc -std=c99 -O1 -I. -Ilibtwolame examples/stream_output.c .task-build/libtwolame.a -lm -o .task-build/stream_output
rm -f .task-build/example.mp2
.task-build/stream_output .task-build/example.mp2
test -s .task-build/example.mp2
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in Fields Flow Compatibility; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
