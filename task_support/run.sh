#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-baseline}" in
baseline) exec bash task_support/production-baseline.sh ;;
target)
  test -s tests/wipe_contract.c
  mkdir -p .task-build

cc -std=c99 -O2 -Isrc -I. -DTASK_WIPE_TEST=1 -x c -c task_support/driver.c -o .task-build/driver-observed.o
cc -std=c99 -O2 -Isrc -I. -DTASK_WIPE_TEST=1 tests/wipe_contract.c .task-build/driver-observed.o src/monocypher.c -o .task-build/target-observed
cc -std=c99 -O2 -Isrc -I. -UTASK_WIPE_TEST -x c -c task_support/driver.c -o .task-build/driver-release.o
cc -std=c99 -O2 -Isrc -I. -UTASK_WIPE_TEST tests/wipe_contract.c .task-build/driver-release.o src/monocypher.c -o .task-build/target-release
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  for build in observed release; do
    printf 'TARGET_BUILD %s\n' "$build"
    if .task-build/target-"$build" >"$output_log" 2>&1; then status=0; else status=$?; fi
    cat "$output_log"
    [[ $status == 0 ]] || exit "$status"
    if grep -q '^FAIL ' "$output_log"; then exit 4; fi
    for group in authentication lifetime compatibility; do
      grep -Eq "^GROUP $group cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
    done
    grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
  done
  exec bash task_support/production-baseline.sh ;;
*) printf 'Use baseline or target.\n' >&2; exit 64 ;;
esac
