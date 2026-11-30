#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/task_regression.cpp; fi
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
mkdir -p .task-build

c++ -std=c++17 -I. -Ishared/DSPFilters/include shared/DSPFilters/source/Bessel.cpp shared/DSPFilters/source/Biquad.cpp shared/DSPFilters/source/Butterworth.cpp shared/DSPFilters/source/Cascade.cpp shared/DSPFilters/source/ChebyshevI.cpp shared/DSPFilters/source/ChebyshevII.cpp shared/DSPFilters/source/Custom.cpp shared/DSPFilters/source/Design.cpp shared/DSPFilters/source/Documentation.cpp shared/DSPFilters/source/Elliptic.cpp shared/DSPFilters/source/Filter.cpp shared/DSPFilters/source/Legendre.cpp shared/DSPFilters/source/Param.cpp shared/DSPFilters/source/PoleFilter.cpp shared/DSPFilters/source/RBJ.cpp shared/DSPFilters/source/RootFinder.cpp shared/DSPFilters/source/State.cpp task_support/baseline.cpp -lm -o "$dir/baseline"
if [[ $mode == target ]]; then
  test -s shared/DSPFilters/source/ZeroPhase.cpp
test -s shared/DSPFilters/include/DspFilters/ZeroPhase.h
c++ -std=c++17 -I. -Ishared/DSPFilters/include shared/DSPFilters/source/Bessel.cpp shared/DSPFilters/source/Biquad.cpp shared/DSPFilters/source/Butterworth.cpp shared/DSPFilters/source/Cascade.cpp shared/DSPFilters/source/ChebyshevI.cpp shared/DSPFilters/source/ChebyshevII.cpp shared/DSPFilters/source/Custom.cpp shared/DSPFilters/source/Design.cpp shared/DSPFilters/source/Documentation.cpp shared/DSPFilters/source/Elliptic.cpp shared/DSPFilters/source/Filter.cpp shared/DSPFilters/source/Legendre.cpp shared/DSPFilters/source/Param.cpp shared/DSPFilters/source/PoleFilter.cpp shared/DSPFilters/source/RBJ.cpp shared/DSPFilters/source/RootFinder.cpp shared/DSPFilters/source/State.cpp shared/DSPFilters/source/ZeroPhase.cpp task_support/api_probe.cpp -lm -o "$dir/api"
"$dir/api"
c++ -std=c++17 -I. -Ishared/DSPFilters/include shared/DSPFilters/source/Bessel.cpp shared/DSPFilters/source/Biquad.cpp shared/DSPFilters/source/Butterworth.cpp shared/DSPFilters/source/Cascade.cpp shared/DSPFilters/source/ChebyshevI.cpp shared/DSPFilters/source/ChebyshevII.cpp shared/DSPFilters/source/Custom.cpp shared/DSPFilters/source/Design.cpp shared/DSPFilters/source/Documentation.cpp shared/DSPFilters/source/Elliptic.cpp shared/DSPFilters/source/Filter.cpp shared/DSPFilters/source/Legendre.cpp shared/DSPFilters/source/Param.cpp shared/DSPFilters/source/PoleFilter.cpp shared/DSPFilters/source/RBJ.cpp shared/DSPFilters/source/RootFinder.cpp shared/DSPFilters/source/State.cpp shared/DSPFilters/source/ZeroPhase.cpp task_support/driver.c tests/task_regression.cpp -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -rf "$dir"; rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in ZeroPhase; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
"$dir/baseline"
