#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-baseline}" in
baseline) exec bash task_support/production-baseline.sh ;;
target)
  test -s tests/hash_audit.c
  mkdir -p .task-build

cc -std=c99 -O2 -Isrc -I.  -x c -c task_support/driver.c -o .task-build/driver-standard.o
cc -std=c99 -O2 -Isrc -I.  -x c -c src/uthash_audit.c -o .task-build/uthash_audit-standard.o
cc -std=c99 -O2 -Isrc -I.  tests/hash_audit.c .task-build/uthash_audit-standard.o .task-build/driver-standard.o  -o .task-build/target-standard
  output_log=$(mktemp "${TMPDIR:-/tmp}/hash-audit.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  for build in standard; do
    printf 'TARGET_BUILD %s\n' "$build"
    if .task-build/target-"$build" >"$output_log" 2>&1; then status=0; else status=$?; fi
    cat "$output_log"
    [[ $status == 0 ]] || exit "$status"
    if grep -q '^FAIL ' "$output_log"; then exit 4; fi
    for group in dual_index rollback unknown_records; do
      grep -Eq "^GROUP $group cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
    done
    grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
  done
  exec bash task_support/production-baseline.sh ;;
*) printf 'Use baseline or target.\n' >&2; exit 64 ;;
esac
