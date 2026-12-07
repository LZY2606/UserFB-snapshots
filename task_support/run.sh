#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/shell_contracts.cpp; fi
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  task_build=$(cat .task-build/current-path)
cmake -S task_support -B "$task_build" -DTASK_TARGET=ON -DTASK_DRIVER=ON > .task-build/driver-configure.log 2>&1
rm -f "$task_build/CMakeFiles/task_driver.dir/driver.c.o" "$task_build/task_driver"
find "$task_build/CMakeFiles/task_driver.dir" -name '*.o' -type f -delete
cmake --build "$task_build" --target task_driver -j 6 > .task-build/driver-build.log 2>&1 || { tail -30 .task-build/driver-build.log; exit 1; }
cp "$task_build/task_driver" .task-build/target
  # Prefer the session-private TMPDIR (the platform default temp root may be
  # restricted in a sandboxed build); fall back to the plain mktemp.
  output_log="$(mktemp -p "${TMPDIR:-/tmp}" 2>/dev/null || mktemp)"
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in orientation nesting publication; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
task_build=$(cat .task-build/current-path)
"$task_build/task_baseline"
