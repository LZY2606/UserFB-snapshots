#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_tests/shared.cpp; fi
task_target=OFF
if [[ $mode == target ]]; then task_target=ON; fi
cmake -S task_support -B .task-build/cmake -DTASK_TARGET="$task_target" -DCMAKE_BUILD_TYPE=Release
cmake --build .task-build/cmake --clean-first -j 4
if [[ $mode == target ]]; then
  .task-build/consume
test -s examples/shared_compaction.cpp
rm -f .task-build/shared-example.txt
if .task-build/shared_example .task-build/shared-example.txt; then
  :
else
  task_example_status=$?
  echo "EXAMPLE_RUN_FAILED status=$task_example_status" >&2
  exit "$task_example_status"
fi
if [[ ! -s .task-build/shared-example.txt ]]; then
  echo "EXAMPLE_OUTPUT_MISSING_AFTER_RUN" >&2
  exit 47
fi
.task-build/check_example .task-build/shared-example.txt
  output_log=$(mktemp -p "${TMPDIR:-/tmp}" task_run.XXXXXX)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in phases execution compat; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
