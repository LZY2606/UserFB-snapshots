#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
temp=$(mktemp -d)
trap 'rm -rf "$temp"' EXIT
if [[ "$mode" != baseline && "$mode" != target ]]; then exit 2; fi
export GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local
if [[ -z "${GOMODCACHE:-}" ]]; then export GOMODCACHE="$temp/modules"; fi
if [[ "$mode" == baseline ]]; then
  go run ./task_checks/baseline.go
else
  test -s task_security_test.go
  go test . -run '^TestTaskSecurityContract$' -json -count=1 | tee "$temp/test.json"
  grep -E '"Action":"pass".*"Test":"TestTaskSecurityContract"' "$temp/test.json" >/dev/null
fi
