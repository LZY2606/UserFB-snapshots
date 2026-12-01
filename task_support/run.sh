#!/usr/bin/env bash
set -euo pipefail
path=effects/dropout_repair_test.go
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
GOPROXY=off GOSUMDB=off GOTOOLCHAIN=local GOWORK=off go test ./effects -run "^TestPinnedEqualizerPCM$" -count=1 -v -mod=vendor
