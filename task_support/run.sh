#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/mixed_checks.cpp; fi
mkdir -p .task-build
if [[ $(uname -s) == Darwin ]]; then task_cxxlib=-lc++; else task_cxxlib=-lstdc++; fi
make -j2 CC=cc CFLAGS_COMMON='-O2 -c -I./hmp3/src/pub -DIEEE_FLOAT -D_FILE_OFFSET_BITS=64' LFLAGS="-lm $task_cxxlib"
objects=()
for object in builds/release/*.o; do objects+=("$object"); done
ar rcs .task-build/libhmp3.a "${objects[@]}"
c++ -std=c++11 -O2 -I. -Ihmp3/src/pub task_support/baseline.cpp -o .task-build/baseline
if [[ $mode == target ]]; then
  c++ -std=c++11 -O2 -I. -Ihmp3/src/pub -x c++ task_support/driver.c tests/mixed_checks.cpp -x none .task-build/libhmp3.a -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in transform entropy pipeline; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
 .task-build/baseline
builds/release/hmp3 .task-build/input.wav .task-build/baseline.mp3 -B64 -M0 -A44100 -U0 -X0 -SBT100 -D > .task-build/encoder.log 2>&1
.task-build/baseline check
cmp .task-build/baseline.mp3 task_support/legacy.mp3
