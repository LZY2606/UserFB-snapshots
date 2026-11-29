#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/context_wrap.c; fi
source task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  cc "${task_public_cflags[@]}" -Werror=implicit-function-declaration task_support/api_consumer.c "${task_libs[@]}" -o .task-build/api_consumer
.task-build/api_consumer
test -s examples/context_wrap_preview.c
cc "${task_cflags[@]}" examples/context_wrap_preview.c "${task_libs[@]}" -o .task-build/context_wrap_preview
cc -std=c99 task_support/check_preview.c -o .task-build/check_preview
preview_dir=$(mktemp -d .task-build/preview.XXXXXX)
.task-build/context_wrap_preview "$preview_dir/context.pgm"
.task-build/check_preview "$preview_dir/context.pgm"
cc "${task_cflags[@]}" task_support/driver.c tests/context_wrap.c "${task_libs[@]}" -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in context_shapes global_breaks render_lifetime; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline; fi
