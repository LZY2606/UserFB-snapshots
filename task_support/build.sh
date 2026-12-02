#!/bin/bash
set -euo pipefail
mkdir -p .task-build
cc -std=gnu11 -O1 -D_GNU_SOURCE -I . mangle.c input.c power.c colorcmp.c libhfuzz/instrument.c libhfuzz/memorycmp.c libhfuzz/colortrace.c libhfcommon/files.c libhfcommon/log.c libhfcommon/util.c task_support/baseline.c -pthread -lm $(test "$(uname -s)" = Darwin && echo -Wl,-dead_strip || echo -Wl,--gc-sections) -ffunction-sections -fdata-sections -o .task-build/baseline
