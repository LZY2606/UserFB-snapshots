#!/bin/bash
set -euo pipefail
extra=()
for file in *.c; do
 case "$file" in
 arch.c|cmdline.c|dict.c|display.c|fuzz.c|honggfuzz.c|input.c|mangle.c|power.c|report.c|sancov.c|socketfuzzer.c|subproc.c) ;;
 *) extra+=("$file");;
 esac
done
stripflag=-Wl,--gc-sections
if [[ $(uname -s) == Darwin ]]; then stripflag=-Wl,-dead_strip; fi
cc -std=gnu11 -O1 -D_GNU_SOURCE -ffunction-sections -fdata-sections -fno-optimize-sibling-calls -I . task_support/driver.c tests/color_cmp.c mangle.c input.c power.c fuzz.c libhfuzz/*.c libhfcommon/*.c "${extra[@]}" -pthread -lm "$stripflag" -o .task-build/target
