#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode != baseline && $mode != target ]]; then exit 2; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
 test -s node/projects/geodesic-distance/vector-heat.js
 test -s node/projects/geodesic-distance/decal.js
 test -s task_tests/log_map.js
 test -s examples/geodesic_decal.js
 rm -f .task-build/decal.obj
 node examples/geodesic_decal.js .task-build/decal.obj
 test -s .task-build/decal.obj
 node task_support/verify_obj.js .task-build/decal.obj
 output_log=$(mktemp)
 trap 'rm -f "$output_log"' EXIT
 node task_support/driver.js >"$output_log" 2>&1
 cat "$output_log"
 for group in connection coordinates decal; do
  grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
 done
 grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
node task_support/baseline.js
