#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then
  test -s test/contour-index.js
  test -s lib/contour-index.js
  test -s example/contour-index.js
  node task_support/api_consumer.js
  mkdir -p .task-build
  node task_support/runner.js > .task-build/tests.log 2>&1 || { task_rc=$?; cat .task-build/tests.log; exit "$task_rc"; }
  cat .task-build/tests.log
  for group in topology geometry selection; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" .task-build/tests.log
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' .task-build/tests.log
  rm -f .task-build/components.obj
  node example/contour-index.js .task-build/components.obj
  test -s .task-build/components.obj
  grep -Eq '^v [-+0-9.]' .task-build/components.obj
  grep -Eq '^f [1-9]' .task-build/components.obj
fi
node task_support/baseline.js
