#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
scanner=.task-build/bin/cppcheck
test -x "$scanner"
mkdir -p .task-build/scans
for name in constant relation safe; do
 "$scanner" --quiet --library=std --platform=unix64 --check-level=exhaustive --enable=warning '--template={id}:{line}:{message}' task_support/fixtures/"$name".c >.task-build/scans/"$name".out 2>&1
done
grep -q '^bufferAccessOutOfBounds:6:' .task-build/scans/constant.out
! grep -q '^bufferAccessOutOfBounds:' .task-build/scans/safe.out
! grep -q '^allocationSizeRelation:' .task-build/scans/safe.out
printf 'CONSTANT_OVERRUN_DETECTED line=6\nSAFE_RELATION_QUIET\n'
# The new diagnostic is intentionally not required by this starting-point check.
if grep -q '^allocationSizeRelation:' .task-build/scans/relation.out; then
 printf 'RELATION_DIAGNOSTIC_PRESENT\n'
else
 printf 'RELATION_DIAGNOSTIC_ABSENT\n'
fi
printf 'RELATION_WITNESS n=65537 capacity=1 requested=65537\n'
# Verify the witness independently with native integer semantics.
c++ -std=c++17 task_support/witness.cpp -o .task-build/witness
.task-build/witness
