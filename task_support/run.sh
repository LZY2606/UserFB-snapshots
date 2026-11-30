#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s libmpeg/test/dvd-ac3-test.c; fi
mkdir -p .task-build
cc -std=c11 -O1 -Wall -Wextra -I. -Ilibmpeg/include -Ilibmpeg/source libmpeg/source/*.c task_support/baseline.c -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s libmpeg/source/mpeg-dvd-ac3.c
cc -std=c11 -O1 -Wall -Wextra -Werror=implicit-function-declaration -I. -Ilibmpeg/include -Ilibmpeg/source libmpeg/source/*.c task_support/api-consumer.c -o .task-build/api-consumer
.task-build/api-consumer
cc -std=c11 -O1 -Wall -Wextra -Werror=implicit-function-declaration -I. -Ilibmpeg/include -Ilibmpeg/source libmpeg/source/*.c task_support/driver.c libmpeg/test/dvd-ac3-test.c -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in substreams timestamps boundaries; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
