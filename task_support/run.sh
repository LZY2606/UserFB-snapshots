#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_tests/skin.cpp; fi
mkdir -p .task-build
c++ -std=c++11 -O1 -include cctype -I . task_support/baseline.cpp -o .task-build/baseline
c++ -std=c++11 -O1 -include cctype src.cmd/Main.cpp -o .task-build/cli
if [[ $mode == target ]]; then
  c++ -std=c++11 -O1 -include cctype -I . task_support/driver.c task_tests/skin.cpp -o .task-build/target
test -s examples/skin_lod.cpp
c++ -std=c++11 -O1 -include cctype -I . examples/skin_lod.cpp -o .task-build/skin-example
c++ -std=c++11 -O1 task_support/check_artifact.cpp -o .task-build/check-artifact
rm -f .task-build/skin-lod.txt
.task-build/skin-example .task-build/skin-lod.txt
.task-build/check-artifact .task-build/skin-lod.txt
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in objective deformation sequence compatibility; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
.task-build/cli .task-build/grid.obj .task-build/cli.obj 0.375 7
.task-build/baseline .task-build/cli.obj
