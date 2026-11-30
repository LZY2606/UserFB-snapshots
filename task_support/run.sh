#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/rc_cases.c; fi
. task_support/build.sh
if [[ $mode == target ]]; then
  test -s tests/rc_oracle.h
test -s tests/rc_oracle.c
test -s examples/rc_trace.c
cc $task_flags -include tests/rc_oracle.h examples/rc_trace.c "$task_obj/libcodec.a" -lm -o "$task_obj/example"
task_example=$(mktemp -d .task-build/example.XXXXXX)
"$task_obj/example" "$task_example/trace.csv"
test -s "$task_example/trace.csv"
cc $task_flags -include tests/rc_oracle.h task_support/driver.c tests/rc_cases.c tests/rc_oracle.c "$task_obj/libcodec.a" -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in Feedback Window Stream; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == target ]]; then . task_support/audit.sh; fi
.task-build/baseline
