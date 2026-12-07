#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
temp=$(mktemp -d)
trap 'rm -rf "$temp"' EXIT
if [[ "$mode" != baseline && "$mode" != target ]]; then exit 2; fi
fixture="task_checks/$mode.c"
if [[ ! -s "$fixture" ]]; then
  printf 'missing native fixture: %s\n' "$fixture" >&2
  exit 2
fi
if [[ "$mode" == "target" ]]; then
  # The target fixture exercises the opt-in tree depth limit. It links the
  # repository's allocator test interface (test_malloc/test_free plus the
  # allocation counters from the unit suite) so a depth-rejected container
  # can be proven not to have grown the parser stack or allocated child
  # storage first. The forced include only provides the allocator prototype
  # to test-system.c, which otherwise expects it from the unit mpack-config.h.
  cc -I src -I test/unit/src \
    -DMPACK_STDLIB=1 -DMPACK_STDIO=1 \
    -DMPACK_MALLOC=test_malloc -DMPACK_FREE=test_free \
    -include stdio.h \
    -include test/unit/src/test-system.h \
    "$fixture" src/mpack/*.c test/unit/src/test-system.c \
    -o "$temp/run"
else
  cc -I src "$fixture" src/mpack/*.c -o "$temp/run"
fi
"$temp/run"
