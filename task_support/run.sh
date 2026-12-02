#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-baseline}" in
baseline) exec bash task_support/production-baseline.sh ;;
target)
  test -s tests/copy_constraint_audit.c
  mkdir -p .task-build
cmake -S . -B .task-build/safestring -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_UNITTESTS=OFF -DCMAKE_C_FLAGS=-D__STDC_WANT_LIB_EXT1__=0
cmake --build .task-build/safestring --target safestring_static -j2
cc -std=c99 -O2 -Iinclude -Isafeclib -D__STDC_WANT_LIB_EXT1__=0 -I.  -x c -c task_support/driver.c -o .task-build/driver-standard.o
cc -std=c99 -O2 -Iinclude -Isafeclib -D__STDC_WANT_LIB_EXT1__=0 -I.  tests/copy_constraint_audit.c .task-build/driver-standard.o .task-build/safestring/libsafestring_static.a -o .task-build/target-standard
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  for build in standard; do
    printf 'TARGET_BUILD %s\n' "$build"
    if .task-build/target-"$build" >"$output_log" 2>&1; then status=0; else status=$?; fi
    cat "$output_log"
    [[ $status == 0 ]] || exit "$status"
    if grep -q '^FAIL ' "$output_log"; then exit 4; fi
    for group in copy_rejections move_ranges callback_order; do
      grep -Eq "^GROUP $group cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
    done
    grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
  done
  exec bash task_support/production-baseline.sh ;;
*) printf 'Use baseline or target.\n' >&2; exit 64 ;;
esac
