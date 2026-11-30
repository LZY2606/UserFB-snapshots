#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
src=task_support/baseline.c
cc -std=c99 -DWEBVTT_STATIC=1 -Iinclude -O2 "$src" src/libwebvtt/*.c -o "$out/vtt"
"$out/vtt"
