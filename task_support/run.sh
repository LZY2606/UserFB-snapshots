#!/usr/bin/env bash
set -euo pipefail
path=m3u8/trick_preview_test.go
if [[ "$1" == target ]]; then
  if [[ ! -s "$path" ]]; then
    echo "missing target regression: $path" >&2
    exit 2
  fi
  bash task_support/verify.sh "$path"
  exit
fi
if [[ "$1" != baseline ]]; then
  exit 2
fi
GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local GOWORK=off go test ./m3u8 -run "^TestPinnedHLSRoundtrip$" -count=1 -v
