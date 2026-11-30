#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/decimate_cases.c; fi
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  cc -std=c99 -O2 -Werror=implicit-function-declaration -Iinclude -Isrc -I.task-build/core task_support/api_probe.c .task-build/core/src/CMakeFiles/samplerate.dir/src_halfband.c.o .task-build/core/src/CMakeFiles/samplerate.dir/src_decimate.c.o .task-build/core/src/libsamplerate.a -lm -o .task-build/api_probe
.task-build/api_probe
test -s examples/decimate_example.c
cc -std=c99 -O2 -Werror=implicit-function-declaration -Iinclude examples/decimate_example.c .task-build/core/src/CMakeFiles/samplerate.dir/src_halfband.c.o .task-build/core/src/CMakeFiles/samplerate.dir/src_decimate.c.o .task-build/core/src/libsamplerate.a -lm -o .task-build/example
example_output=$(mktemp .task-build/example-XXXXXX)
rm -f "$example_output"
.task-build/example "$example_output"
test -s "$example_output"
cc -std=c99 -O2 task_support/inspect_example.c -lm -o .task-build/inspect_example
.task-build/inspect_example "$example_output"
cc -std=c99 -O2 -Werror=implicit-function-declaration -I. -Iinclude -Itask_support tests/decimate_cases.c task_support/driver.c .task-build/core/src/CMakeFiles/samplerate.dir/src_halfband.c.o .task-build/core/src/CMakeFiles/samplerate.dir/src_decimate.c.o .task-build/core/src/libsamplerate.a -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in kernel cascade lifecycle; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
