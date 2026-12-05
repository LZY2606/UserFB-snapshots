#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_tests/mpeg2.cpp; fi
mkdir -p .task-build
production=$(find src -name '*.cpp' -type f | sort)
for kind in iframe pframe bframe; do c++ -std=c++17 -O2 -Isrc -Isrc/decoder test/native/test_decode_${kind}.cpp $production -o .task-build/upstream_${kind}; done
if [[ $mode == target ]]; then
  c++ -std=c++17 -O2 -I. -Isrc -Isrc/decoder task_support/driver.c task_tests/mpeg2.cpp $production -o .task-build/target
  # Keep the capture log inside the writable build dir: bare `mktemp` on
  # macOS uses the per-user /var/folders temp, which may be unavailable in
  # sandboxed/CI shells; .task-build was just created above.
  output_log=".task-build/target-run.$$.log"
  : > "$output_log"
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in syntax pixels stream; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
(cd test/native && ../../.task-build/upstream_iframe && ../../.task-build/upstream_pframe && ../../.task-build/upstream_bframe)
