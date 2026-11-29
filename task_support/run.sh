#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s test/bitmap/bitmap.cpp; fi
source task_support/build.sh
if [[ $mode == target ]]; then
  c++ "${task_cxxflags[@]}" task_support/api_consumer.cpp "${task_libs[@]}" -o .task-build/api_consumer
.task-build/api_consumer
cc -std=c11 -Werror=implicit-function-declaration -I. -Iinclude -I.task-build/lib/include -c task_support/c_api_consumer.c -o .task-build/c_api_consumer.o
c++ .task-build/c_api_consumer.o "${task_libs[@]}" -o .task-build/c_api_consumer
.task-build/c_api_consumer
test -s examples/bitmap_preview.cpp
c++ "${task_cxxflags[@]}" examples/bitmap_preview.cpp "${task_libs[@]}" -o .task-build/bitmap_preview
c++ -std=c++17 task_support/check_preview.cpp -o .task-build/check_preview
preview_dir=$(mktemp -d .task-build/preview.XXXXXX)
.task-build/bitmap_preview "$preview_dir/bitmap.pam"
.task-build/check_preview "$preview_dir/bitmap.pam"
c++ "${task_cxxflags[@]}" -x c++ task_support/driver.c test/bitmap/bitmap.cpp -x none "${task_libs[@]}" -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in indexed_units ordered_pixels phase_cache; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline; fi
