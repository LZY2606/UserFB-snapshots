#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_support/feature_check.cpp; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s src/TransientTimeline.cpp
cc -std=c99 -c libs/kiss_fft130/kiss_fft.c -o .task-build/kiss.o
c++ -std=c++17 -DUSE_KISS_FFT -Isrc -Ilibs/kiss_fft130 -I. -x c++ -c task_support/driver.c -o .task-build/driver.o
c++ -std=c++17 -DUSE_KISS_FFT -Isrc -Ilibs/kiss_fft130 -I. task_support/feature_check.cpp .task-build/driver.o src/TransientTimeline.cpp src/Gist.cpp src/CoreFrequencyDomainFeatures.cpp src/CoreTimeDomainFeatures.cpp src/MFCC.cpp src/OnsetDetectionFunction.cpp src/WindowFunctions.cpp src/Yin.cpp .task-build/kiss.o -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  if grep -q '^FAIL ' "$output_log"; then exit 4; fi
  for group in timeline discontinuities observations; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
bash task_support/production-baseline.sh
