#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -s minimp3_test.c
test -s task_support/upstream-vectors.c
test -s task_support/upstream-vectors.list
mkdir -p .task-build
cc -std=c99 -O2 -DMINIMP3_NO_SIMD -I. task_support/upstream-vectors.c -lm -o .task-build/upstream-vectors
count=0
references=0
decode_only=0
while IFS=$'	' read -r bit ref; do
    test -f "$bit" || { echo "UPSTREAM_VECTOR_MISSING_INPUT $bit"; exit 65; }
    if [[ "$ref" == - ]]; then
        [[ "$bit" == vectors/l3-nonstandard-big-iscf.bit ]] || exit 67
        .task-build/upstream-vectors "$bit"
        decode_only=$((decode_only+1))
    else
        test -f "$ref" || { echo "UPSTREAM_VECTOR_MISSING_REFERENCE $ref"; exit 66; }
        .task-build/upstream-vectors "$bit" "$ref"
        references=$((references+1))
    fi
    count=$((count+1))
    echo "UPSTREAM_VECTOR_PASS $bit reference=$ref"
done < task_support/upstream-vectors.list
[[ "$count" == 83 && "$references" == 82 && "$decode_only" == 1 ]]
echo "UPSTREAM_PCM_VECTORS cases=$count references=$references decode_only=$decode_only COMPLETE"
