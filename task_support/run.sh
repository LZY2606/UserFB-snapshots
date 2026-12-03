#!/bin/sh
set -eu
export GOPROXY=off GOSUMDB=off
work=$(mktemp -d "${TMPDIR:-/tmp}/calc-check.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM
export GOCACHE="$work/cache"
case "${1:-}" in
 baseline)
  go test -mod=vendor -race -count=1 -timeout=30s -v -run '^TestSourceBaseline' .
  ;;
 target)
  test -s shutdown_test.go
  go test -mod=vendor -race -count=1 -timeout=60s -json ./... > "$work/tests.json"
  bash task_support/check-groups.sh "$work/tests.json"
  go run -mod=vendor ./task_support/draincheck > "$work/consumer.log"
  grep -q 'DRAIN_CONSUMER accepted=1 reply=49 close=1001 health=200' "$work/consumer.log"
  go run -mod=vendor ./cmd/calc-server -selftest > "$work/demo.log"
  grep -q 'CALC_SHUTDOWN_OK' "$work/demo.log"
  cat "$work/consumer.log" "$work/demo.log"
  ;;
 *) echo 'usage: bash task_support/run.sh baseline|target' >&2; exit 2;;
esac
