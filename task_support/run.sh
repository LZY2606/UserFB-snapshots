#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/deblock_contract.c; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  cc -std=c99 -O1 -I. -Isrc -Itask_support -Itests src/*.c task_support/fixture.c task_support/driver.c tests/deblock_contract.c tests/deblock_ref.c -o .task-build/target
  output_log=$(mktemp "${TMPDIR:-/tmp}/dc_deblock_target.XXXXXX" 2>/dev/null || mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in strength threshold order; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
bash task_support/baseline.sh
