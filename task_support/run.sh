#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/soft_lsp_contract.c; fi
cmake -S . -B .task-build/upstream -DBUILD_SHARED_LIBS=OFF -DUNITTEST=OFF -DLPCNET=OFF -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_NO_PACKAGE_REGISTRY=ON
cmake --build .task-build/upstream --target codec2 c2dec -j2
cc -std=c99 -I .task-build/upstream -I src task_support/startpoint.c .task-build/upstream/src/libcodec2.a -lm -o .task-build/startpoint
if [[ $mode == target ]]; then
  cc -std=c99 -I . -I src -I .task-build/upstream task_support/driver.c tests/soft_lsp_contract.c .task-build/upstream/src/libcodec2.a -lm -o .task-build/target
  output_log=$(mktemp "${TMPDIR:-/tmp}/task-soft1300.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in Posterior Speech Compatibility; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/startpoint
