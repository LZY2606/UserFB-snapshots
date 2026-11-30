#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
src=task_support/baseline.c
cc -std=c99 -O2 -I. -Itask_support -Ilibtwolame "$src" libtwolame/*.c -lm -o "$out/codec"
"$out/codec"
