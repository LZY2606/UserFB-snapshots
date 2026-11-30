#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
[[ $mode == baseline || $mode == target ]] || exit 64
if [[ $mode == target ]]; then
  test -s checks/target.cpp
  test -s include/tinynurbs/core/develop.h
  test -s src/develop.cpp
  test -s src/develop_mesh.cpp
  test -s examples/develop_strip.cpp
fi
. task_support/build.sh
if [[ $mode == target ]]; then
  "$CXX" "${flags[@]}" -x c++ task_support/driver.c checks/target.cpp "${prod[@]}" -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in isometry cut_traces production; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
  "$CXX" "${flags[@]}" examples/develop_strip.cpp "${prod[@]}" -o .task-build/example
  rm -rf .task-build/demo
  mkdir .task-build/demo
  .task-build/example .task-build/demo
  for mesh in source.obj flat.obj; do
    test -s ".task-build/demo/$mesh"
    grep -Eq '^v ' ".task-build/demo/$mesh"
    grep -Eq '^f ' ".task-build/demo/$mesh"
  done
  test -s .task-build/demo/traces.csv
  [[ $(wc -l < .task-build/demo/traces.csv) -ge 2 ]]
fi
.task-build/baseline
