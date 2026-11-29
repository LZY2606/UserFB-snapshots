#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/fm_feedback.c; fi
mkdir -p .task-build
cmake -S . -B .task-build/lib -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DCMAKE_BUILD_TYPE=Release -DENABLE_SF3=OFF -DFLUIDLITE_BUILD_STATIC=ON -DFLUIDLITE_BUILD_SHARED=OFF
cmake --build .task-build/lib --target fluidlite-static --clean-first -j 2
cc -std=c99 -Werror=implicit-function-declaration -Iinclude -Itask_support task_support/baseline.c .task-build/lib/libfluidlite.a -lm -o .task-build/baseline
if [[ $mode == target ]]; then
  cc -std=c99 -Werror=implicit-function-declaration -Iinclude -Itask_support task_support/api_consumer.c .task-build/lib/libfluidlite.a -lm -o .task-build/api_consumer
.task-build/api_consumer
test -s examples/fm_feedback.c
cc -std=c99 -Werror=implicit-function-declaration -Iinclude -I. examples/fm_feedback.c .task-build/lib/libfluidlite.a -lm -o .task-build/example
rm -f .task-build/fm_feedback.f32
.task-build/example .task-build/fm_feedback.f32
if ! test -s .task-build/fm_feedback.f32; then echo EXAMPLE_OUTPUT_MISSING >&2; exit 35; fi
c++ -std=c++17 task_support/check_artifact.cpp -o .task-build/artifact_check
.task-build/artifact_check .task-build/fm_feedback.f32
cc -std=c99 -I. -c task_support/driver.c -o .task-build/driver.o
cc -std=c99 -Werror=implicit-function-declaration -I. -Iinclude tests/fm_feedback.c .task-build/driver.o .task-build/lib/libfluidlite.a -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in recurrence voices stream; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline; fi
