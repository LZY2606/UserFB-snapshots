#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/transient_contract.c; fi
if [[ $mode == target ]]; then
 test -s tests/transient_model.h
 test -s tests/transient_model.c
fi
bash task_support/build.sh "$mode"
if [[ $mode == baseline ]]; then
 cc -std=c99 -O2 -fwrapv -D__unused= -I. -Iaacenc/inc -Iaacenc/basic_op -Icommon/include task_support/baseline.c .task-build/libaac.a -lm -o .task-build/baseline
fi
if [[ $mode == target ]]; then
  cc -std=c99 -O2 -fwrapv -D__unused= -I. -Iaacenc/inc -Iaacenc/basic_op -Icommon/include -include tests/transient_model.h task_support/driver.c tests/transient_model.c tests/transient_contract.c .task-build/libaac.a -lm -o .task-build/target
  output_log=$(mktemp "${TMPDIR:-/tmp}/voaac-target.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in detector threshold encoded; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline; fi
