#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
export GOPROXY=off GOTOOLCHAIN=local GOSUMDB=off
mkdir -p .task-build
task_cache=$(mktemp -d "$PWD/.task-build/cache.XXXXXX")
export GOMODCACHE="$task_cache/mod" GOCACHE="$task_cache/build"
mkdir -p "$GOMODCACHE" "$GOCACHE"
if [[ $mode == target ]]; then
  test -s pkg/gcc/task_application_test.go
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  (
set -e
test -s pkg/gcc/application_limited.go
test -s examples/application_limited/main.go
go list -mod=vendor -f '{{join .GoFiles "\n"}}' ./pkg/gcc | grep -Fxq application_limited.go
go build -mod=vendor ./pkg/gcc
go run -mod=vendor ./task_support/api_consumer
go run -mod=vendor ./examples/application_limited
go test -mod=vendor -count=1 -v ./pkg/gcc -run '^TestApplication(Attribution|Control|Lifecycle)$'
go test -mod=vendor -race -count=1 ./pkg/gcc -run '^TestApplication(Attribution|Control|Lifecycle)$'
) >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in TestApplicationAttribution TestApplicationControl TestApplicationLifecycle; do
    grep -Eq "^=== RUN +${group}$" "$output_log"
    grep -Eq "^--- PASS: ${group} " "$output_log"
    if grep -Eq "^[[:space:]]*--- (SKIP|FAIL): ${group}([/ ]|$)" "$output_log"; then exit 4; fi
    grep -Eq "TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
  done
  grep -qx 'PASS' "$output_log"
fi
go test -mod=vendor -count=1 -v ./pkg/gcc -run '^(TestSendSideBWE|TestSendSideBWE_ErrorOnWriteRTCPAtClosedState|TestRateControllerRun|TestRateCalculator)$'
