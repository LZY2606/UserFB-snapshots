#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
bash task_support/run.sh target
for mutation in analysis_sign high_history recursive_delay; do
 work=$(mktemp -d "${TMPDIR:-/tmp}/speex-qmf-$mutation.XXXXXX")
 tar -cf - --exclude=.task-build . | tar -xf - -C "$work"
 (cd "$work" && patch -s -p1 < "task_support/mutants/$mutation.patch")
 set +e
 (cd "$work" && bash task_support/run.sh target) >"$work/result.log" 2>&1
 task_rc=$?
 set -e
 cat "$work/result.log"
 [[ $task_rc == 4 ]] || { echo "MUTANT_REJECTED_INCORRECTLY name=$mutation status=$task_rc"; exit 1; }
 grep -q 'CONTENT_MISMATCH' "$work/result.log"
 for variant in float fixed; do
  set +e
  (cd "$work" && ".task-build/tests-$variant") >"$work/result-$variant.log" 2>&1
  variant_rc=$?
  set -e
  cat "$work/result-$variant.log"
  [[ $variant_rc == 4 ]] || { echo "MUTANT_VARIANT_FAILURE name=$mutation variant=$variant status=$variant_rc"; exit 1; }
  grep -q 'CONTENT_MISMATCH' "$work/result-$variant.log"
 done
 echo "DETECTED $mutation"
done
echo 'QMF_CONTRACT_OK mutants=3'
