#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
src=task_support/baseline.c
cc -std=c11 -O2 -Iinclude "$src" src/sbc.c src/bits.c -o "$out/codec"
"$out/codec"
