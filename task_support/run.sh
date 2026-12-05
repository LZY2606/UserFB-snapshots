#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_support/contracts.cpp; fi
mkdir -p .task-build
if [ ! -f .task-build/libyoga.a ] || [ -n "$(find yoga -type f -newer .task-build/libyoga.a -print -quit)" ]; then
  for src in yoga/*.cpp yoga/*/*.cpp; do c++ -std=c++20 -O0 -I. -c "$src" -o ".task-build/$(basename "$src").o"; done
  ar rcs .task-build/libyoga.a .task-build/*.cpp.o
fi
if [[ $mode == target ]]; then
  c++ -std=c++20 -I. -x c++ task_support/driver.c task_support/contracts.cpp -x none .task-build/libyoga.a -o .task-build/target
  # Keep the captured log inside the build directory: some sandboxes deny
  # writes to the system temp directory that a bare `mktemp` selects.
  output_log=".task-build/target-output.log"
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in intrinsic percent cache; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
c++ -std=c++20 -I. task_support/baseline.cpp .task-build/libyoga.a -o .task-build/baseline
.task-build/baseline
