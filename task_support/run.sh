#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/timeline.c; fi
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  cc -std=c99 -D_POSIX_C_SOURCE=200809L -O1 -Werror=implicit-function-declaration -Isrc -I. -include src/timeline.h task_support/consumer.c .task-build/libanim.a -lm -o .task-build/consumer
.task-build/consumer
test -s example/timeline-cpu.c
cc -std=c99 -D_POSIX_C_SOURCE=200809L -O1 -Werror=implicit-function-declaration -Isrc -I. -include src/timeline.h task_support/driver.c tests/timeline.c .task-build/libanim.a -lm -o .task-build/target
cc -std=c99 -D_POSIX_C_SOURCE=200809L -O1 -Werror=implicit-function-declaration -Isrc -I. -include src/timeline.h example/timeline-cpu.c .task-build/libanim.a -lm -o .task-build/timeline_example
example_output=$(.task-build/timeline_example)
printf '%s\n' "$example_output"
grep -q '^TIMELINE_DEMO_OK$' <<< "$example_output"
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in live_source publication lifetime; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/normal
