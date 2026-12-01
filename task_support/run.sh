#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/hrd_audit_cases.c; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  test -s tools/hrd_audit.c
  test -s tools/hrd_audit.h
  test -s tools/hrd_audit_main.c
  test -s examples/hrd_roundtrip.c
  cc -std=c99 -O1 -I. -include tools/hrd_audit.h -c tools/hrd_audit.c -o .task-build/hrd_audit.o
  cc -std=c99 -O1 -I. -include tools/hrd_audit.h task_support/api_consumer.c .task-build/hrd_audit.o -lm -o .task-build/api_consumer
  cc -std=c99 -O1 -I. -include tools/hrd_audit.h tools/hrd_audit_main.c .task-build/hrd_audit.o -lm -o .task-build/hrd_audit
  cc -std=c99 -O1 -I. -I.task-build/x264 examples/hrd_roundtrip.c .task-build/x264/libx264.a -lm -lpthread -o .task-build/hrd_roundtrip
  rm -f .task-build/example.264 .task-build/example.tsv
  .task-build/hrd_roundtrip .task-build/example
  test -s .task-build/example.264
  test -s .task-build/example.tsv
  .task-build/api_consumer .task-build/example.264 .task-build/example.tsv
  .task-build/hrd_audit .task-build/example.264 .task-build/example.tsv
  # Build the isolated mutant copies first so the Production test group can
  # drive those real producer/audit processes itself.
  bash task_support/mutations.sh
  cc -std=c99 -O1 -I. -I.task-build/x264 tests/hrd_audit_cases.c task_support/driver.c .task-build/hrd_audit.o .task-build/x264/libx264.a -lm -lpthread -o .task-build/target
  output_log=.task-build/target-output.log
  rm -f "$output_log"
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in Syntax Clock Production; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline .task-build/baseline
