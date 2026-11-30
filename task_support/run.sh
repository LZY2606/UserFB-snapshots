#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/nonblocking_cases.c; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  cc -std=c99 -Werror=implicit-function-declaration -Iinclude -Ideps/opus/include -Itask_support task_support/api_probe.c .task-build/libopusenc.a .task-build/opus/libopus.a -lm -o .task-build/api_probe
.task-build/api_probe
test -s examples/nonblocking_example.c
cc -std=c99 -Werror=implicit-function-declaration -Iinclude -Ideps/opus/include -Itask_support examples/nonblocking_example.c .task-build/libopusenc.a .task-build/opus/libopus.a -lm -o .task-build/example
example_output=$(mktemp .task-build/example-XXXXXX)
rm -f "$example_output"
.task-build/example "$example_output"
test -s "$example_output"
cc -std=c99 -Ideps/opus/include -Itask_support task_support/inspect_file.c .task-build/opus/libopus.a -lm -o .task-build/inspect_file
.task-build/inspect_file "$example_output"
cc -std=c99 -Werror=implicit-function-declaration -I. -Iinclude -Ideps/opus/include -Itask_support tests/nonblocking_cases.c task_support/driver.c .task-build/libopusenc.a .task-build/opus/libopus.a -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in consume pages finish; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
