#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == baseline ]]; then exec node task_support/baseline.mjs; fi
if [[ $mode != target ]]; then exit 2; fi
test -s src/core/AffineRig.js
test -s test/affine_rig.test.mjs
test -s examples/affine-rig.mjs
node task_support/api_probe.mjs
output_log=$(mktemp)
example_dir=$(mktemp -d)
trap 'rm -f "$output_log"; rm -f "$example_dir/scene.json" "$example_dir/edited.json"; rmdir "$example_dir" 2>/dev/null || true' EXIT
set +e
node task_support/check.mjs >"$output_log" 2>&1
status=$?
set -e
cat "$output_log"
[[ $status == 0 ]] || exit "$status"
for group in coupled publication roundtrip native; do
  grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
done
grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
node examples/affine-rig.mjs "$example_dir"
test -s "$example_dir/scene.json"
test -s "$example_dir/edited.json"
node task_support/example_check.mjs "$example_dir"
node task_support/normal.mjs
