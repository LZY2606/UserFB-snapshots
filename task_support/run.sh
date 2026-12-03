#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
export GOTOOLCHAIN=local GOPROXY=off GOSUMDB=off
export GOCACHE="${TMPDIR:-/tmp}/task-graphql-go-cache"
if [[ $mode == target ]]; then
  test -s incremental_test.go
  # Use a template under TMPDIR: bare `mktemp` falls back to the OS user
  # temp dir (e.g. /var/folders/... on macOS), which may be unwritable in
  # sandboxed runs. The template form is portable across macOS and Linux.
  output_log=$(mktemp "${TMPDIR:-/tmp}/task-graphql-incremental.XXXXXX")
  trap 'rm -f "$output_log"' EXIT
  set +e
  go test -count=1 -v -timeout=60s . -run '^TestIncremental(Delivery|CancelBubble|Isolation)$' >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in TestIncrementalDelivery TestIncrementalCancelBubble TestIncrementalIsolation; do
    grep -Eq "^=== RUN +${group}$" "$output_log"
    grep -Eq "^--- PASS: ${group} " "$output_log"
    if grep -Eq "^[[:space:]]*--- (SKIP|FAIL): ${group}([/ ]|$)" "$output_log"; then exit 4; fi
    grep -Eq "TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
  done
  grep -qx 'PASS' "$output_log"
fi
go run ./task_support/baseline
