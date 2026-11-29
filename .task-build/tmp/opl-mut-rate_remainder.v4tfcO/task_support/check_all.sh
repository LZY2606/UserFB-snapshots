#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode != baseline && $mode != target ]]; then echo INVALID_MODE >&2; exit 2; fi
bash task_support/run.sh "$mode"
if [[ $mode == baseline ]]; then exit 0; fi
for mutation in carrier feedback rate_remainder; do
  mutant_dir=$(mktemp -d "${TMPDIR:-/tmp}/opl-mut-${mutation}.XXXXXX")
  tar -c --exclude=.task-build --exclude=.git -f - . | tar -xf - -C "$mutant_dir"
  (cd "$mutant_dir"; git apply "task_support/mutations/${mutation}.patch")
  mutant_log=".task-build/mutation-${mutation}.log"
  set +e
  (cd "$mutant_dir"; bash task_support/run.sh target) >"$mutant_log" 2>&1
  mutant_exit=$?
  set -e
  if [[ $mutant_exit == 0 ]]; then echo "UNDETECTED_${mutation}" >&2; exit 45; fi
  if ! grep -q '^PRODUCTION_BUILD_OK$' "$mutant_log" || ! grep -q '^TARGET_BUILD_OK$' "$mutant_log" || ! grep -q '^FAIL ' "$mutant_log"; then
    echo "WRONG_FAILURE_LOCATION_${mutation}" >&2; tail -30 "$mutant_log" >&2; exit 46
  fi
  grep -m 1 '^FAIL ' "$mutant_log"
  echo "DETECTED_${mutation} exit=${mutant_exit}"
done
echo OPL_QUANTIZATION_COMPLETE
