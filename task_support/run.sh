#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s checks/paired.cpp; fi
mkdir -p .task-build
c++ -std=c++17 -O2 -I. task_support/baseline.cpp -o .task-build/baseline
if [[ $mode == target ]]; then
  c++ -std=c++17 -O2 -I. paired_controller.cpp -x c++ task_support/driver.c checks/paired.cpp -o .task-build/target
  c++ -std=c++17 -O2 -I. paired_controller.cpp examples/paired.cpp -o .task-build/example
  mkdir -p .task-build/demo
  .task-build/example .task-build/demo
  test -s .task-build/demo/paired.svg
  output_log=$(mktemp 2>/dev/null || true)
  if [[ -z "${output_log:-}" ]]; then
    # Sandboxed environments may deny the system temp directory; keep the
    # captured target log inside the writable build directory.
    mkdir -p .task-build
    output_log=".task-build/target-output.$$.log"
    : > "$output_log"
  fi
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in search contact skinning; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
