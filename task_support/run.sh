#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
export GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local
case ${1:?baseline or target} in
baseline)
 go test -json -count=1 -run '^TestDIProductionBaseline$' . > task_support/baseline.events.json
 node task_support/assert-events.cjs task_support/baseline.events.json TestDIProductionBaseline;;
target)
 test -f lazy_dependencies_test.go
 go test -json -count=1 ./... > task_support/target.events.json
 node task_support/assert-events.cjs task_support/target.events.json TestDIProductionBaseline TestLazyDependencies/planning TestLazyDependencies/resolution TestLazyDependencies/runtime_cycle;;
*) exit 2;; esac
