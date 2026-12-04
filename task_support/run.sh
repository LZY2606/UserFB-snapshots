#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
export GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local
cache_root="${TASK_CACHE_DIR:-$(mktemp -d)}"
export GOCACHE="$cache_root/build" GOMODCACHE="$cache_root/modules"
cleanup() { rm -f "${output_log:-}"; if [[ -z "${TASK_CACHE_DIR:-}" ]]; then rm -rf "$cache_root"; fi; }
trap cleanup EXIT
if [[ $mode == target ]]; then
  test -s upload_contract_test.go
  output_log=$(mktemp)
  trap cleanup EXIT
  set +e
  ( go test -race -count=1 -v . -run '^TestUpload(Association|Lifetime|HTTP)$' && go run ./cmd/upload-demo ) >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in TestUploadAssociation TestUploadLifetime TestUploadHTTP; do
    grep -Eq "^=== RUN +${group}$" "$output_log"
    grep -Eq "^--- PASS: ${group} " "$output_log"
    if grep -Eq "^[[:space:]]*--- (SKIP|FAIL): ${group}([/ ]|$)" "$output_log"; then exit 4; fi
    grep -Eq "TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
  done
  grep -qx 'PASS' "$output_log"
fi
go test -count=1 -v ./...
