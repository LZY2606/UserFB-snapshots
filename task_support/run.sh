#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/sp_switch_cases.c; fi
mkdir -p .task-build
cc -std=c99 -O1 -Isrc -I. src/*.c task_support/fixture.c task_support/consumer.c -o .task-build/consumer
cc -std=c99 -O1 task_support/check_yuv.c -o .task-build/check_yuv
if [[ $mode == target ]]; then
  cc -std=c99 -O1 -Isrc -I. src/*.c task_support/driver.c tests/sp_switch_cases.c -o .task-build/target
.task-build/consumer switch
test -s examples/sp_decode.c
cc -std=c99 -O1 -Isrc -I. src/*.c examples/sp_decode.c -o .task-build/example
example_dir=$(mktemp -d .task-build/example.XXXXXX)
.task-build/example .task-build/switch.264 "$example_dir/decoded.yuv"
.task-build/check_yuv "$example_dir/decoded.yuv"
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in syntax switching reference; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/consumer normal
