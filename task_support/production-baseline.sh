#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
fn=task_support/baseline.c
temp=$(mktemp -d "${TMPDIR:-/tmp}/task-.XXXXXXXX")
trap 'rm -rf "$temp"' EXIT
cc -std=c11 -O2 -Iinclude "$fn" source/*.c -lm -o "$temp/check" && "$temp/check"
