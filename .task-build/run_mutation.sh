#!/bin/bash
set -euo pipefail
cd "$PWD"
base=.task-build/mut
rm -rf "$base"; mkdir -p "$base"
for mutation in carrier feedback rate_remainder; do
  mutant_dir="$base/${mutation}"
  mkdir -p "$mutant_dir"
  tar -c --exclude=.task-build --exclude=.git -f - . | tar -xf - -C "$mutant_dir"
  (cd "$mutant_dir"; git apply "task_support/mutations/${mutation}.patch")
  mutant_log="$base/mutation-${mutation}.log"
  set +e
  (cd "$mutant_dir"; bash task_support/run.sh target) >"$mutant_log" 2>&1
  mutant_exit=$?
  set -e
  echo "mutation=$mutation exit=$mutant_exit"
  if [[ $mutant_exit == 0 ]]; then echo "UNDETECTED_${mutation}"; continue; fi
  if ! grep -q '^PRODUCTION_BUILD_OK$' "$mutant_log" || ! grep -q '^TARGET_BUILD_OK$' "$mutant_log" || ! grep -q '^FAIL ' "$mutant_log"; then
    echo "WRONG_FAILURE_LOCATION_${mutation}"; tail -20 "$mutant_log"; continue
  fi
  grep -m 1 '^FAIL ' "$mutant_log"
  echo "DETECTED_${mutation}"
done
