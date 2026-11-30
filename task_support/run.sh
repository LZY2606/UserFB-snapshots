#!/usr/bin/env bash
set -euo pipefail
path=task_support/overrun_events_test.c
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
build=$(mktemp -d "${TMPDIR:-/tmp}/ebur128.XXXXXX")
trap 'rm -rf "$build"' EXIT
cc -std=c11 -Iebur128 task_support/base.c ebur128/ebur128.c ebur128/ebur128/once.pthread.c -pthread -lm -o "$build/probe"
"$build/probe"
