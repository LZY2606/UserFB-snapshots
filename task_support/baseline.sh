#!/usr/bin/env bash
set -eu
target="${1:-task_support/baseline.c}"
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
cc -O2 -I src "$target" -lm -o "$out/fontstash-test"
"$out/fontstash-test"
