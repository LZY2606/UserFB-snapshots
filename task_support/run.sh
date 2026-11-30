#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/alpha_target.cpp; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s src/alpha_tape.hpp
  test -s src/alpha_tape.cpp
fi
c++ -std=c++17 -O1 -I. task_support/baseline.cpp -o .task-build/baseline
c++ -std=c++17 -O1 -I. test/test.cpp -o .task-build/upstream
if [[ $mode == target ]]; then
  test -s examples/alpha_record.cpp
test -s examples/alpha_replay.cpp
c++ -DCANVAS_ITY_ALPHA_CAPTURE -std=c++17 -O1 -I. -include src/alpha_tape.hpp src/alpha_tape.cpp task_support/api_probe.cpp -o .task-build/api_probe
.task-build/api_probe
c++ -DCANVAS_ITY_ALPHA_CAPTURE -std=c++17 -O1 -I. -include src/alpha_tape.hpp -x c++ src/alpha_tape.cpp tests/alpha_target.cpp task_support/driver.c -o .task-build/target
c++ -DCANVAS_ITY_ALPHA_CAPTURE -std=c++17 -O1 -I. -include src/alpha_tape.hpp src/alpha_tape.cpp examples/alpha_record.cpp -o .task-build/record
c++ -std=c++17 -O1 -I. -include src/alpha_tape.hpp src/alpha_tape.cpp examples/alpha_replay.cpp -o .task-build/replay
c++ -std=c++17 -O1 -I. -include src/alpha_tape.hpp src/alpha_tape.cpp task_support/artifact_probe.cpp -o .task-build/artifact_probe
mkdir -p .task-build/output
rm -f .task-build/output/capture.bin .task-build/output/record.ppm .task-build/output/replay.ppm .task-build/output/gradients.txt
.task-build/record .task-build/output
test -s .task-build/output/capture.bin
test -s .task-build/output/record.ppm
.task-build/replay .task-build/output
test -s .task-build/output/replay.ppm
test -s .task-build/output/gradients.txt
.task-build/artifact_probe .task-build/output
  output_log=$(mktemp "${TMPDIR:-/tmp}/canvas_ity_target.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in visibility writes transport; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
.task-build/upstream --plain --subset 'global*'
.task-build/upstream --plain --subset clip
.task-build/upstream --plain --subset save_restore
