#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
inputs=task_support/baseline.c

cc -std=c11 -Iebur128 -Iebur128/queue $inputs ebur128/ebur128.c ebur128/ebur128/once.pthread.c -pthread -lm -o "$out/check"
"$out/check"
