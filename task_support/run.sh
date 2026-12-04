#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == baseline ]]; then
  node --no-warnings --loader ./task_support/loader.mjs task_support/baseline.mjs
elif [[ $mode == target ]]; then
  test -s test/morph-target.mjs
  test -s example/morph-target.mjs
  # Plain mktemp honors the OS temp dir, which can be outside a sandbox;
  # fall back to TMPDIR when that location is not writable.
  out=$(mktemp 2>/dev/null || mktemp --tmpdir="${TMPDIR:-/tmp}")
  trap 'rm -f "$out"' EXIT
  node --no-warnings --loader ./task_support/loader.mjs task_support/cases.mjs >"$out" 2>&1
  cat "$out"
  grep -qx MORPH_TARGET_COMPLETE "$out"
  for group in loader sampling skinning; do grep -Eq "^GROUP $group cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$out"; done
  node --no-warnings --loader ./task_support/loader.mjs example/morph-target.mjs >"$out" 2>&1
  cat "$out"
  grep -qx MORPH_DEMO_OK "$out"
  node --no-warnings --loader ./task_support/loader.mjs task_support/baseline.mjs --normal
else exit 2; fi
