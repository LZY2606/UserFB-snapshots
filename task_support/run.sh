#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then
  test -s source/zita-resampler/scrub-resampler.h
  test -s source/scrub-resampler.cc
  test -s tests/scrub_contract.cpp; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  c++ -std=c++14 -O2 -pthread -I. -Isource task_support/driver.c tests/scrub_contract.cpp .task-build/libzita.a -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in coordinate bandlimit source; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
c++ -std=c++14 -O2 -pthread -Isource task_support/baseline.cpp .task-build/libzita.a -lm -o .task-build/baseline
.task-build/baseline
