#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -s internal/openvex/task_regression_test.go
fixed=internal/openvex/task_fixed_probe_test.go
trap 'rm -f "$fixed"' EXIT
cp task_support/fixed_probe.go.in "$fixed"
out=$(mktemp)
trap 'rm -f "$fixed" "$out"' EXIT
GOTOOLCHAIN=local GOPROXY=off GOSUMDB=off GOWORK=off go test -count=1 -timeout 60s -v ./internal/openvex -run '^(TestTaskFixedProbe|TestTaskRegression)$' >"$out" 2>&1 || { cat "$out"; exit 1; }
cat "$out"
for name in TestTaskFixedProbe TestTaskRegression; do
  grep -Eq "^--- PASS: $name " "$out"
done
grep -Eq 'TASK_GROUP_DONE TestTaskRegression checks=[1-9][0-9]*$' "$out"
if grep -Eq -- '--- (SKIP|FAIL):' "$out"; then exit 2; fi
