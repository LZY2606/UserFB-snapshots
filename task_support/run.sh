#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
export GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local
case ${1:?baseline or target} in
baseline)
 go test -json -count=1 -run '^TestWorkflowBaseline$' . > task_support/baseline.events.json
 node task_support/assert-events.cjs task_support/baseline.events.json TestWorkflowBaseline;;
target)
 test -f parallel_regions_test.go
 go test -json -count=1 ./... > task_support/target.events.json
 node task_support/assert-events.cjs task_support/target.events.json TestWorkflowBaseline TestParallelRegions/macrostep TestParallelRegions/conflicts TestParallelRegions/callbacks;;
*) exit 2;; esac
