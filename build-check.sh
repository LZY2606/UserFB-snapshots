#!/bin/sh
# Local build & check helper. Uses repo-local Go caches so nothing outside the
# workspace is written. Delete .gocache/.gopath/.build to force a clean build.
set -eu
cd "$(dirname "$0")"
export GOTELEMETRY=off
export GOCACHE="$PWD/.gocache"
export GOPATH="$PWD/.gopath"
export GOTMPDIR="${TMPDIR:-$PWD/.gocache}"
go build ./...
go test ./...
node task_support/check-inputs.mjs
node task_support/run-checks.mjs
