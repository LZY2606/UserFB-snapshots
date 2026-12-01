#!/usr/bin/env bash
set -euo pipefail
test -s "$1"
bash task_support/run.sh baseline
log=$(mktemp)
trap 'rm -f "$log"' EXIT
GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local GOWORK=off go test ./effects -run '^TestTask' -count=1 -v -mod=vendor | tee "$log"
grep -Eq '^--- PASS: TestTask[A-Za-z0-9_]* [(]' "$log"
