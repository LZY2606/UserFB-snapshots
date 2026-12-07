#!/bin/bash
# Build the single-case runner against a mutation and run named cases.
set -u
cd "$(dirname "$0")/.."
M=$1; shift
SRCS=$(ls src/*.c | grep -v 'h264bsd_deblocking.c')
cc -std=c99 -O1 -I. -Isrc -Itask_support -Itests \
  .task-build/run_one.c tests/deblock_contract.c tests/deblock_ref.c \
  $SRCS ".task-build/mut/${M}.c" \
  -o ".task-build/run_one_${M}" || { echo BUILD_FAIL; exit 99; }
for name in "$@"; do
  echo "----- ${M} :: ${name} -----"
  ".task-build/run_one_${M}" "$name" 2>&1 | grep -E "DEB_DIFF|STREAM_DIFF|FAIL|RAN" | head -8
done
