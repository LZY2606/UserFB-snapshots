#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/template_cases.c; fi
mkdir -p .task-build
cc -std=c99 -Wall -Wextra -Isrc task_support/baseline.c src/libinjection_sqli.c -o .task-build/baseline
if [[ $mode == target ]]; then
  cc -std=c99 -Wall -Wextra -I. -Isrc task_support/driver.c tests/template_cases.c src/libinjection*.c -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in anchors slots origins compat; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
if [[ $mode == target ]]; then
  test -s examples/template_demo.c
  cc -std=c99 -Wall -Wextra -I. -Isrc examples/template_demo.c src/libinjection*.c -o .task-build/demo
  .task-build/demo | tee .task-build/demo.log
  grep -qx TEMPLATE_DEMO_OK .task-build/demo.log
fi
