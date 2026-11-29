#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
cache_root=$(mktemp -d)
trap 'rm -rf "$cache_root"' EXIT
export GOMODCACHE="$cache_root/mod" GOCACHE="$cache_root/cache" GOPROXY=off GOTOOLCHAIN=local GOSUMDB=off
if [[ $mode == target ]]; then
  test -s mkvcore/seekreader_test.go
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  (
set -e
for source in seekindex.go seekreader.go; do
  test -s "mkvcore/$source"
  go list -f '{{range .GoFiles}}{{println .}}{{end}}' ./mkvcore | grep -qx "$source"
done
test -s examples/seek-reader/main.go
go run task_support/api_consumer.go
go run ./examples/seek-reader > "$cache_root/example.out"
grep -qx '1 V1 200' "$cache_root/example.out"
grep -qx '2 A0 90' "$cache_root/example.out"
test "$(wc -l < "$cache_root/example.out" | tr -d ' ')" = 2
cat "$cache_root/example.out"
go test ./mkvcore -run '^TestSeek(Anchors|Epoch|Errors)$' -v -count=1 -timeout=30s
) >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in TestSeekAnchors TestSeekEpoch TestSeekErrors; do
    grep -Eq "^=== RUN +${group}$" "$output_log"
    grep -Eq "^--- PASS: ${group} " "$output_log"
    if grep -Eq "^[[:space:]]*--- (SKIP|FAIL): ${group}([/ ]|$)" "$output_log"; then exit 4; fi
    grep -Eq "TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
  done
  grep -qx 'PASS' "$output_log"
fi
go run task_support/baseline.go
