#!/bin/bash
set -euo pipefail
export GOCACHE="${TMPDIR:-/tmp}/task-go-cache"
cd "$(dirname "$0")/.."
mode=${1:-baseline}
env GOTOOLCHAIN=local GOPROXY=off GOSUMDB=off go build ./...
if [[ $mode == target ]]; then
  test -s contract/request_scope_test.go
  output_log=$(mktemp "${TMPDIR:-/tmp}/task-output.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  env GOTOOLCHAIN=local GOPROXY=off GOSUMDB=off go test -count=1 -v ./contract >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in TestScopeLifetime TestScopeReentry TestScopeResponse; do
    grep -Eq "^=== RUN +${group}$" "$output_log"
    grep -Eq "^--- PASS: ${group} " "$output_log"
    if grep -Eq "^[[:space:]]*--- (SKIP|FAIL): ${group}([/ ]|$)" "$output_log"; then exit 4; fi
    grep -Eq "TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
  done
  grep -qx 'PASS' "$output_log"
fi
env GOTOOLCHAIN=local GOPROXY=off GOSUMDB=off go run ./task_support/baseline
