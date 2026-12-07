#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
case "$mode" in baseline|target) ;; *) exit 64 ;; esac
export GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local GOWORK=off
if [[ $mode == target ]]; then
  test -s boundary_coverage_test.go
  output_log=$(mktemp "${TMPDIR:-/tmp}/gofuzz-target.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  go test -vet=off -count=1 -v -run '^TestBoundaryCoverage$' . >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in TestBoundaryCoverage; do
    grep -Eq "^=== RUN +${group}$" "$output_log"
    grep -Eq "^--- PASS: ${group} " "$output_log"
    if grep -Eq "^[[:space:]]*--- (SKIP|FAIL): ${group}([/ ]|$)" "$output_log"; then exit 4; fi
    grep -Eq "TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
  done
  grep -qx 'PASS' "$output_log"
fi
bash task_support/production-baseline.sh
