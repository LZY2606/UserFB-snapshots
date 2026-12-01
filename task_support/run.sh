#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then
  test -s src/tests/task_seek_fence.c
  grep -Eq "^[[:space:]]*mlt_consumer_seek_fenced;" src/framework/mlt.vers
fi
export MLT_REPOSITORY="$PWD/.task-build/empty-modules"
export MLT_DATA="$PWD/.task-build/empty-data"
export MLT_PROFILES_PATH="$PWD/.task-build/empty-data"
mkdir -p .task-build/empty-modules .task-build/empty-data
cmake -S task_support -B .task-build -DCMAKE_BUILD_TYPE=Debug -DTASK_TARGET="$([[ $mode == target ]] && echo ON || echo OFF)"
cmake --build .task-build --clean-first -j 4
if [[ $mode == target ]]; then
  test -s src/framework/mlt_consumer.h
test -s src/framework/mlt_consumer.c
test -s examples/seek_fence.c
.task-build/api_probe
.task-build/task_example > .task-build/example.log
cat .task-build/example.log
grep -qx SEEK_FENCE_EXAMPLE_OK .task-build/example.log
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in boundary audio lifetime; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline; fi
