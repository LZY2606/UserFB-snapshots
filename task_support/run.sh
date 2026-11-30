#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then env GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local GOWORK=off go run -mod=readonly ./task_support/contract; fi
if [[ $mode == target ]]; then
  test -s task_support/target_test.go
  output_log=$(mktemp "${TMPDIR:-/tmp}/cors-target.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  env GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local GOWORK=off go test -mod=readonly -count=1 -v ./task_support -run "^TestPolicy(Normal|Boundary)$" >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in TestPolicyNormal TestPolicyBoundary; do
    grep -Eq "^=== RUN +${group}$" "$output_log"
    grep -Eq "^--- PASS: ${group} " "$output_log"
    if grep -Eq "^[[:space:]]*--- (SKIP|FAIL): ${group}([/ ]|$)" "$output_log"; then exit 4; fi
    grep -Eq "TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
  done
  grep -qx 'PASS' "$output_log"
fi
env GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local GOWORK=off go run -mod=readonly ./task_support/baseline
