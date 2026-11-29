#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/cenc_fragment.c; fi
mkdir -p .task-build/lib
if [[ -f .task-build/lib/Makefile ]]; then (cd .task-build/lib && make clean > ../clean.log 2>&1); fi
(cd .task-build/lib && ../../configure --cc=cc > ../build.log 2>&1 && make -j4 lib >> ../build.log 2>&1)
if [[ $mode == target ]]; then
  test -s core/cenc.c
test -s core/cenc.h
cc -std=c99 -I. -I.task-build/lib -include core/cenc.h -c core/cenc.c -o .task-build/cenc-required.o
cc -std=c99 -I. task_support/api_consumer.c .task-build/cenc-required.o .task-build/lib/liblsmash.a -lm -o .task-build/api_consumer
.task-build/api_consumer
cc -std=c99 -I. task_support/driver.c tests/cenc_fragment.c .task-build/cenc-required.o .task-build/lib/liblsmash.a -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in protection association offsets lifecycle; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
cc -std=c99 -I. task_support/baseline.c .task-build/lib/liblsmash.a -lm -o .task-build/baseline
.task-build/baseline
