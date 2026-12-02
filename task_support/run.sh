#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/sfi_cases.c; fi
cmake -S . -B .task-build -DCMAKE_BUILD_TYPE=Release -DZYDIS_BUILD_EXAMPLES=OFF -DZYDIS_BUILD_TOOLS=OFF -DZYDIS_BUILD_TESTS=OFF -DZYDIS_BUILD_DOXYGEN=OFF >/dev/null
cmake --build .task-build -j2
if [[ $mode == target ]]; then
  cc -std=c11 -I. -Iinclude -Idependencies/zycore/include task_support/driver.c tests/sfi_cases.c .task-build/libZydis.a .task-build/zycore/libZycore.a -o .task-build/target
cc -std=c11 -Iinclude -Idependencies/zycore/include examples/sfi.c .task-build/libZydis.a .task-build/zycore/libZycore.a -o .task-build/sfi-demo
.task-build/sfi-demo > .task-build/sfi-demo.log
grep -qx SFI_DEMO_OK .task-build/sfi-demo.log
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in windows entries registers; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
bash task_support/baseline.sh
