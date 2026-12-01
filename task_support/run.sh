#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == baseline ]]; then node task_support/baseline.cjs; exit 0; fi
[[ $mode == target ]]
test -s task_tests/panel_fold.cjs
test -s examples/panel_fold.cjs
for source in createPanelFold.js rigidPanelState.js index.js; do
 test -s "packages/modeling/src/operations/folds/$source"
 node --check "packages/modeling/src/operations/folds/$source"
done
node task_support/consumer.cjs
mkdir -p .task-build
output_log=$(mktemp)
trap 'rm -f "$output_log"' EXIT
set +e
node task_support/panel_checks.cjs task_tests/panel_fold.cjs >"$output_log" 2>&1
run_exit=$?
set -e
cat "$output_log"
[[ $run_exit == 0 ]] || exit "$run_exit"
for group in kinematics continuation geometry; do
 grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
done
grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
mkdir -p .task-build/example-output
rm -f .task-build/example-output/folded.obj .task-build/example-output/restored.obj .task-build/example-output/trajectory.json
node examples/panel_fold.cjs .task-build/example-output
for output in folded.obj restored.obj trajectory.json; do test -s ".task-build/example-output/$output"; done
node task_support/baseline.cjs
