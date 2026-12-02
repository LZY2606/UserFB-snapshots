#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/helper_effects.c; fi
cmake -S . -B .task-build/cmake -DUBPF_SKIP_EXTERNAL=ON -DUBPF_ENABLE_TESTS=OFF -DUBPF_ENABLE_INSTALL=OFF -DUBPF_INSTALL_GIT_HOOKS=OFF -DCMAKE_BUILD_TYPE=Debug
cmake --build .task-build/cmake --target ubpf -j 2
if [[ $mode == target ]]; then
  cc -std=c11 -I. -Ivm/inc -I.task-build/cmake/vm task_support/driver.c tests/helper_effects.c .task-build/cmake/lib/libubpf.a -lm -o .task-build/target
  output_log=$(mktemp "${TMPDIR:-/tmp}/ubpf-target.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in preflight writes dispatch; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
cc -std=c11 -Ivm -Ivm/inc -I.task-build/cmake/vm task_support/baseline.c .task-build/cmake/lib/libubpf.a -lm -o .task-build/baseline
.task-build/baseline
