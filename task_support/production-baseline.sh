#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
fn=task_support/baseline.c
temp=$(mktemp -d "${TMPDIR:-/tmp}/task-.XXXXXXXX")
trap 'rm -rf "$temp"' EXIT
cc -std=c99 -O2 -Isrc "$fn" src/*.c -lm -o "$temp/check" && "$temp/check"
