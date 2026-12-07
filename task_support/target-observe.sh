#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
.task-build/bin/cppcheck --quiet --library=std --platform=unix64 --check-level=exhaustive --enable=warning '--template={id}:{line}:{message}' task_support/fixtures/relation.c > .task-build/target-relation.log 2>&1
grep -q '^allocationSizeRelation:9:' .task-build/target-relation.log
grep '^allocationSizeRelation:9:' .task-build/target-relation.log | grep -q 'n=65537'
grep '^allocationSizeRelation:9:' .task-build/target-relation.log | grep -q 'capacity=1'
grep '^allocationSizeRelation:9:' .task-build/target-relation.log | grep -q 'requested=65537'
printf 'PRODUCTION_RELATION_WITNESS_OK\n'
