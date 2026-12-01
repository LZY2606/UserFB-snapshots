#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s Tests/layer_boolean.c; fi
mkdir -p .task-build
cc -std=c99 -O2 -IInclude -ISource Source/bucketalloc.c Source/dict.c Source/geom.c Source/mesh.c Source/priorityq.c Source/sweep.c Source/tess.c task_support/baseline.c -lm -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s Example/layer_boolean.c
cc -std=c99 -O2 -Werror=implicit-function-declaration -I. -IInclude -ISource Source/bucketalloc.c Source/dict.c Source/geom.c Source/mesh.c Source/priorityq.c Source/sweep.c Source/tess.c task_support/api_consumer.c -lm -o .task-build/api_consumer
.task-build/api_consumer
cc -std=c99 -O2 -I. -IInclude -ISource Source/bucketalloc.c Source/dict.c Source/geom.c Source/mesh.c Source/priorityq.c Source/sweep.c Source/tess.c task_support/driver.c Tests/layer_boolean.c -lm -o .task-build/target
cc -std=c99 -O2 -Werror=implicit-function-declaration -I. -IInclude -ISource Source/bucketalloc.c Source/dict.c Source/geom.c Source/mesh.c Source/priorityq.c Source/sweep.c Source/tess.c Example/layer_boolean.c -lm -o .task-build/example
rm -f .task-build/layers.ppm
.task-build/example .task-build/layers.ppm
test -s .task-build/layers.ppm
LC_ALL=C head -c 2 .task-build/layers.ppm | grep -qx P6
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in layers interfaces lifecycle; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
