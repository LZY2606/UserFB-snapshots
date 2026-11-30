#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/event_time.cpp; fi
sh task_support/build.sh
if [[ $mode == target ]]; then
  c++ -std=c++23 -O1 -DEELY_DEBUG -Ilibs/eely/include -Iexternal/gsl/include -Iexternal/acl/include -I. task_support/consumer.cpp .task-build/libeely.a -o .task-build/consumer
.task-build/consumer
test -s examples/event_time.cpp
c++ -std=c++23 -O1 -DEELY_DEBUG -Ilibs/eely/include -Iexternal/gsl/include -Iexternal/acl/include -I. task_support/driver.c tests/event_time.cpp .task-build/libeely.a -o .task-build/target
c++ -std=c++23 -O1 -DEELY_DEBUG -Ilibs/eely/include -Iexternal/gsl/include -Iexternal/acl/include -I. examples/event_time.cpp .task-build/libeely.a -o .task-build/event_time_example
example_output=$(.task-build/event_time_example)
printf '%s\n' "$example_output"
grep -q '^EVENT_TIME_DEMO_OK$' <<< "$example_output"
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in boundaries chains pipeline; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/normal; .task-build/reproduce; else .task-build/normal; fi
