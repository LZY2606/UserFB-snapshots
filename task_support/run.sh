#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
mkdir -p .task-build
export GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local
export GOCACHE="$PWD/.task-build/gocache" GOMODCACHE="$PWD/.task-build/modcache"
if [[ $mode == target ]]; then
  test -s modulegraph/graph_test.go
  td="${TMPDIR:-/tmp}"
  output_log=$(mktemp "${td%/}/modulegraph.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  go test ./modulegraph -count=1 -v >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in TestGraphInvalidation TestGraphPublication TestGraphSnapshots; do
    grep -Eq "^=== RUN +${group}$" "$output_log"
    grep -Eq "^--- PASS: ${group} " "$output_log"
    if grep -Eq "^[[:space:]]*--- (SKIP|FAIL): ${group}([/ ]|$)" "$output_log"; then exit 4; fi
    grep -Eq "TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
  done
  grep -qx 'PASS' "$output_log"
fi
go run ./task_support/baseline
