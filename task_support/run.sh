#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/playback_curve_target.cpp; fi
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  c++ -std=c++17 -I. -Iinclude -I.task-build/lib task_support/api.cpp .task-build/lib/libaudaspace.a -pthread -o .task-build/api
.task-build/api
c++ -std=c++17 -I. -Iinclude -I.task-build/lib task_support/driver.c tests/playback_curve_target.cpp .task-build/lib/libaudaspace.a -pthread -o .task-build/target
c++ -std=c++17 -I. -Iinclude -I.task-build/lib examples/playback_curve.cpp .task-build/lib/libaudaspace.a -pthread -o .task-build/example
c++ -std=c++17 task_support/check_pcm.cpp -o .task-build/check_pcm
rm -f .task-build/example.f32
.task-build/example .task-build/example.f32
.task-build/check_pcm .task-build/example.f32
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in phase live_edits streaming; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
