#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
cache_root=$(mktemp -d)
export GOMODCACHE="$cache_root/mod" GOCACHE="$cache_root/build"
export GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local
export GOTELEMETRY=off
go build ./go-mp4
if [[ $mode == target ]]; then
  test -s go-mp4/interleave_cases_test.go
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  (
set -e
test -s go-mp4/fragment-layout.go
go list -f '{{range .GoFiles}}{{println .}}{{end}}' ./go-mp4 | grep -Fx 'fragment-layout.go'
go run ./task_support/api-consumer
go test -count=1 -v ./go-mp4 -run '^(TestInterleaveLayout|TestInterleaveClock|TestInterleaveIndex)$'
) >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in TestInterleaveLayout TestInterleaveClock TestInterleaveIndex; do
    grep -Eq "^=== RUN +${group}$" "$output_log"
    grep -Eq "^--- PASS: ${group} " "$output_log"
    if grep -Eq "^[[:space:]]*--- (SKIP|FAIL): ${group}([/ ]|$)" "$output_log"; then exit 4; fi
    grep -Eq "TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
  done
  grep -qx 'PASS' "$output_log"
fi
go run ./task_support/baseline
