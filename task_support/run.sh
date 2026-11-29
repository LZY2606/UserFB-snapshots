#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/camera_feedback.c; fi
task_dl=
if [[ $(uname -s) != Darwin ]]; then task_dl=-ldl; fi
export task_dl
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  test -s examples/camera_feedback.c
cc -std=c99 -I. -Iinclude -Isrc/filter/common task_support/consumer.c .task-build/camera_motion.o -lm $task_dl -o .task-build/consumer
.task-build/consumer
cc -std=c99 -I. -Iinclude -Isrc/filter/common examples/camera_feedback.c .task-build/camera_motion.o -lm $task_dl -o .task-build/example
rm -f .task-build/camera.rgba
.task-build/example .task-build/camera.rgba
test -s .task-build/camera.rgba
[[ $(wc -c < .task-build/camera.rgba) -eq 983040 ]]
cc -std=c99 -I. -Iinclude -Isrc/filter/common task_support/driver.c tests/camera_feedback.c .task-build/camera_motion.o -lm $task_dl -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in motion feedback compatibility; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
