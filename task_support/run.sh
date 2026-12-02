#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-baseline}" in
baseline) exec bash task_support/production-baseline.sh ;;
target)
  test -s tests/nesting_contract.c
  mkdir -p .task-build

cc -std=c99 -O2 -I. -DCJSON_NESTING_LIMIT=6 -x c -c task_support/driver.c -o .task-build/driver-limit6.o
cc -std=c99 -O2 -I. -DCJSON_NESTING_LIMIT=6 tests/nesting_contract.c .task-build/driver-limit6.o cJSON.c -lm -o .task-build/target-limit6
cc -std=c99 -O2 -I. -DCJSON_NESTING_LIMIT=11 -x c -c task_support/driver.c -o .task-build/driver-limit11.o
cc -std=c99 -O2 -I. -DCJSON_NESTING_LIMIT=11 tests/nesting_contract.c .task-build/driver-limit11.o cJSON.c -lm -o .task-build/target-limit11
  output_log=$(mktemp "${TMPDIR:-/tmp}/task-output.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  for build in limit6 limit11; do
    printf 'TARGET_BUILD %s\n' "$build"
    if .task-build/target-"$build" >"$output_log" 2>&1; then status=0; else status=$?; fi
    cat "$output_log"
    [[ $status == 0 ]] || exit "$status"
    if grep -q '^FAIL ' "$output_log"; then exit 4; fi
    for group in parsing printing bounds; do
      grep -Eq "^GROUP $group cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
    done
    grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
  done
  exec bash task_support/production-baseline.sh ;;
*) printf 'Use baseline or target.\n' >&2; exit 64 ;;
esac
