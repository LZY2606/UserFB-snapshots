#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-baseline}" in
baseline) exec bash task_support/production-baseline.sh ;;
target)
  test -s test/internal/owned_growth_contract.c
  mkdir -p .task-build
cmake -S . -B .task-build/wasm3 -DBUILD_WASI=none -DBUILD_TESTS=ON
cmake --build .task-build/wasm3 --target m3 -j2
cc -std=c99 -O2 -Isource -I.  -x c -c task_support/driver.c -o .task-build/driver-standard.o
cc -std=c99 -O2 -Isource -I.  test/internal/owned_growth_contract.c .task-build/driver-standard.o .task-build/wasm3/source/libm3.a -lm -o .task-build/target-standard
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  for build in standard; do
    printf 'TARGET_BUILD %s\n' "$build"
    if .task-build/target-"$build" >"$output_log" 2>&1; then status=0; else status=$?; fi
    cat "$output_log"
    [[ $status == 0 ]] || exit "$status"
    if grep -q '^FAIL ' "$output_log"; then exit 4; fi
    for group in memory table rejection; do
      grep -Eq "^GROUP $group cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
    done
    grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
  done
  exec bash task_support/production-baseline.sh ;;
*) printf 'Use baseline or target.\n' >&2; exit 64 ;;
esac
