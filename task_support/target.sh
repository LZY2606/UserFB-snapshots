#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
bash task_support/run.sh target
export GOPROXY=off GOSUMDB=off
export GOCACHE="${TMPDIR:-/tmp}/session-go-cache"
mkdir -p .task-output
rm -f .task-output/rotation.json
go run -mod=vendor ./cmd/rotation-demo
test -s .task-output/rotation.json
go run -mod=vendor ./task_support/reportcheck .task-output/rotation.json
