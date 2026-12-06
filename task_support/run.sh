#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/bridge_contract.c; fi
mkdir -p .task-build
cc -std=gnu11 -O2 -I. -Iinclude -Iliba52 task_support/baseline.c liba52/*.c -lm -o .task-build/baseline
cc -std=gnu11 -O2 -I. -Iinclude -Iliba52 -Da52_imdct_init=task_reference_init -Da52_imdct_512=task_reference_long -Da52_imdct_256=task_reference_short -c task_support/reference/imdct.c -o .task-build/imdct-reference.o
if [[ $mode == target ]]; then
  cc -std=gnu11 -O2 -DA52_BRIDGE_TEST -I. -Iinclude -Iliba52 task_support/driver.c tests/bridge_contract.c liba52/*.c .task-build/imdct-reference.o -lm -o .task-build/target
  cc -std=gnu11 -O2 -Iinclude tools/gen_bridge_material.c -o .task-build/gen_bridge_material
  .task-build/gen_bridge_material
  # Keep the captured log inside the build tree so restricted sandboxes
  # (where the system temp directory is not writable) can still run the gate.
  output_log=".task-build/target-output.$$.log"
  : >"$output_log"
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in spectral playout lifecycle; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
