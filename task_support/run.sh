#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/display_dissolve.cpp; fi
bash task_support/build.sh
if [[ $mode == target ]]; then
  c++ -std=c++17 -O0 -w -I. -I3rdParty task_support/driver.c tests/display_dissolve.cpp .task-build/libruntime.a -o .task-build/target
c++ -std=c++17 -O0 -w -I. -I3rdParty examples/display_dissolve.cpp .task-build/libruntime.a -o .task-build/dissolve-example
.task-build/dissolve-example
  output_log=$(mktemp "${TMPDIR:-/tmp}/display_dissolve_target.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in Geometry Redirect Lifetime; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
