#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/masked_motion.c; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  test -s examples/masked_stabilize.c
cc -std=c99 -Werror=implicit-function-declaration -DVIDSTAB_STATIC_DEFINE -I. -Isrc -I.task-build/libbuild task_support/consumer.c .task-build/libbuild/libvidstab.a -lm -o .task-build/consumer
.task-build/consumer
cc -std=c99 -DVIDSTAB_STATIC_DEFINE -I. -Isrc -I.task-build/libbuild examples/masked_stabilize.c .task-build/libbuild/libvidstab.a -lm -o .task-build/example
rm -f .task-build/masked.gray
.task-build/example .task-build/masked.gray
test -s .task-build/masked.gray
[[ $(wc -c < .task-build/masked.gray) -eq 614400 ]]
cc -std=c99 -DVIDSTAB_STATIC_DEFINE -I. -Isrc -I.task-build/libbuild task_support/driver.c tests/masked_motion.c .task-build/libbuild/libvidstab.a -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in support search reference; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
