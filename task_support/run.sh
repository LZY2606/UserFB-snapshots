#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_tests/timewarp.cpp; fi
mkdir -p .task-build
c++ -std=c++20 -O2 -I task_support/legacy -Dstftpitchshift=legacy_stftpitchshift -c task_support/legacy/StftPitchShift/StftPitchShift.cpp -o .task-build/legacy.o
c++ -std=c++20 -O2 -I cpp -c cpp/StftPitchShift/StftPitchShift.cpp -o .task-build/production.o
c++ -std=c++20 -O2 -I cpp -I task_support/legacy task_support/baseline.cpp task_support/legacy_abi.cpp .task-build/legacy.o .task-build/production.o -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s cpp/StftPitchShift/TimeWarp.h
test -s cpp/StftPitchShift/TimeWarp.cpp
test -s examples/timewarp.cpp
c++ -std=c++20 -O2 -I . -I cpp -include StftPitchShift/TimeWarp.h -c cpp/StftPitchShift/TimeWarp.cpp -o .task-build/timewarp.o
c++ -std=c++20 -O2 -I . -I cpp task_support/api_consumer.cpp .task-build/timewarp.o .task-build/production.o -o .task-build/api_consumer
.task-build/api_consumer
c++ -std=c++20 -O2 -I . -I cpp -x c++ task_support/driver.c task_tests/timewarp.cpp task_support/legacy_abi.cpp -x none .task-build/timewarp.o .task-build/production.o .task-build/legacy.o -o .task-build/target
c++ -std=c++20 -O2 -I . -I cpp examples/timewarp.cpp .task-build/timewarp.o .task-build/production.o -o .task-build/example
c++ -std=c++20 -O2 task_support/artifact_check.cpp -o .task-build/artifact_check
rm -f .task-build/example.pcm
.task-build/example .task-build/example.pcm
test -s .task-build/example.pcm
.task-build/artifact_check .task-build/example.pcm
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in phase stream legacy; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
