#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/lattice_contract.c; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  test -s tests/lattice_model.h
test -s tests/lattice_model.c
cc -std=c99 -O2 -DNeedFunctionPrototypes=1 -DSASR -DWAV49 -I. -Iinc -include tests/lattice_model.h task_support/driver.c tests/lattice_model.c tests/lattice_contract.c .task-build/libgsm.a -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in coefficients lattice stream; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
