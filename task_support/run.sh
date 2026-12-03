#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-baseline}" in
baseline) exec bash task_support/production-baseline.sh ;;
target)
  test -s test/audit_stats.c
  mkdir -p .task-build
cmake -S . -B .task-build/mimalloc -DMI_BUILD_SHARED=OFF -DMI_BUILD_OBJECT=OFF -DMI_OVERRIDE=OFF -DMI_STATS=ON -DMI_PADDING=ON
cmake --build .task-build/mimalloc --target mimalloc-static -j2
cc -std=c11 -O2 -Iinclude -I.  -x c -c task_support/driver.c -o .task-build/driver-standard.o
cc -std=c11 -O2 -Iinclude -I.  test/audit_stats.c .task-build/driver-standard.o  .task-build/mimalloc/libmimalloc.a -pthread -lm -o .task-build/target-standard
  output_log=$(mktemp "${TMPDIR:-/tmp}/task-audit.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  for build in standard; do
    printf 'TARGET_BUILD %s\n' "$build"
    if .task-build/target-"$build" >"$output_log" 2>&1; then status=0; else status=$?; fi
    cat "$output_log"
    [[ $status == 0 ]] || exit "$status"
    if grep -q '^FAIL ' "$output_log"; then exit 4; fi
    for group in ownership policy replay; do
      grep -Eq "^GROUP $group cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
    done
    grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
  done
  exec bash task_support/production-baseline.sh ;;
*) printf 'Use baseline or target.\n' >&2; exit 64 ;;
esac
