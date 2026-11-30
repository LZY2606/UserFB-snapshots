#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/group_target.c; fi
mkdir -p .task-build
build_dir=$(mktemp -d .task-build/obj.XXXXXX)
for src in source/*.c; do
  test -s "$src"
  cc -std=c11 -O0 -DPLUTOVG_BUILD_STATIC -Iinclude -Isource -I. -c "$src" -o "$build_dir/$(basename "$src" .c).o"
done
cc -std=c11 -DPLUTOVG_BUILD_STATIC -Iinclude -I. task_support/baseline.c "$build_dir"/*.o -lm -o .task-build/baseline
if [[ $mode == target ]]; then
  cc -std=c11 -Werror=implicit-function-declaration -DPLUTOVG_BUILD_STATIC -Iinclude -I. task_support/api_consumer.c "$build_dir"/*.o -lm -o .task-build/api_consumer
.task-build/api_consumer
test -s examples/group_demo.c
cc -std=c11 -DPLUTOVG_BUILD_STATIC -Iinclude -I. examples/group_demo.c "$build_dir"/*.o -lm -o .task-build/group_demo
example_output=$(mktemp .task-build/group.XXXXXX)
rm -f "$example_output"
.task-build/group_demo "$example_output"
test -s "$example_output"
head -c 2 "$example_output" | grep -Eq '^P[36]$'
cc -std=c11 -DPLUTOVG_BUILD_STATIC -Iinclude -I. task_support/driver.c tests/group_target.c "$build_dir"/*.o -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in shape backdrop nesting state; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
