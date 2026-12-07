#!/bin/bash
# Build the registered contract against a MUTATED h264bsd_deblocking.c and
# run the driver. Usage: run_mutation.sh <mut_chroma|mut_order>
set -u
cd "$(dirname "$0")/.."
M=$1
SRCS=$(ls src/*.c | grep -v 'h264bsd_deblocking.c')
cc -std=c99 -O1 -I. -Isrc -Itask_support -Itests \
  $SRCS ".task-build/mut/${M}.c" \
  task_support/fixture.c task_support/driver.c \
  tests/deblock_contract.c tests/deblock_ref.c \
  -o ".task-build/target_${M}" || { echo "BUILD_FAIL $M"; exit 99; }
".task-build/target_${M}" > ".task-build/mut_${M}.log" 2>&1
echo "MUTATION=$M EXIT=$?"
grep -E "FAIL|DEB_DIFF|STREAM_DIFF|GROUP|TARGET_COMPLETE" ".task-build/mut_${M}.log" | head -25
