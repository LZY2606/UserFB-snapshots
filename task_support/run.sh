#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_tests/fit.cpp; fi
cmake -S task_support -B .task-build -DCMAKE_BUILD_TYPE=Release
cmake --build .task-build -j 2
if [[ $mode == target ]]; then
  c++ -std=c++23 -O1 -UNDEBUG -Wno-deprecated-declarations -I . -I include -I vendor/eigen task_support/driver.c task_tests/fit.cpp .task-build/upstream/liblibnurbs.a -o .task-build/target
test -s examples/fit_surface.cpp
c++ -std=c++23 -O1 -UNDEBUG -Wno-deprecated-declarations -I . -I include -I vendor/eigen examples/fit_surface.cpp .task-build/upstream/liblibnurbs.a -o .task-build/fit-example
c++ -std=c++23 -O1 -UNDEBUG -Wno-deprecated-declarations -I . -I include -I vendor/eigen task_support/check_artifact.cpp .task-build/upstream/liblibnurbs.a -o .task-build/check-artifact
mkdir -p .task-build/fit-demo
rm -f .task-build/fit-demo/fitted.surface .task-build/fit-demo/fit.txt
.task-build/fit-example .task-build/fit-demo
.task-build/check-artifact .task-build/fit-demo
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in linearization coupling constraints production; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
