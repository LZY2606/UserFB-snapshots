#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
mkdir -p .task-build
export GOTOOLCHAIN=local GOWORK=off GOFLAGS=-mod=vendor GOCACHE="$PWD/.task-build/go-cache"
if [[ $mode == target ]]; then
  test -s ln/suggestive_test.go
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  go test -v -count=1 ./ln -run '^(TestCurvatureFields|TestContourTopology|TestSceneIntegration)$' >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in TestCurvatureFields TestContourTopology TestSceneIntegration; do
    grep -Eq "^=== RUN +${group}$" "$output_log"
    grep -Eq "^--- PASS: ${group} " "$output_log"
    if grep -Eq "^[[:space:]]*--- (SKIP|FAIL): ${group}([/ ]|$)" "$output_log"; then exit 4; fi
    grep -Eq "TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
  done
  grep -qx 'PASS' "$output_log"
fi
go test -v -count=1 ./ln -run '^TestBaseline$'

if [[ $mode == target ]]; then
  test -s cmd/suggestive/main.go
  rm -f .task-build/suggestive.svg
  go run ./cmd/suggestive .task-build/suggestive.svg
  test -s .task-build/suggestive.svg
  grep -q '<svg' .task-build/suggestive.svg
  grep -Eq '<(polyline|path)' .task-build/suggestive.svg
fi
