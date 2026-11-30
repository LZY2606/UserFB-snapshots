#!/usr/bin/env bash
set -euo pipefail
test -s "$1"
bash task_support/run.sh baseline
build=$(mktemp -d "${TMPDIR:-/tmp}/ebur128.XXXXXX")
trap 'rm -rf "$build"' EXIT
# When invoked through task_review/run.sh the cc wrapper on PATH detects the
# target itself and appends task_review/driver.c plus the repo root include.
# For a standalone invocation (no TASK_REVIEW_TARGET) supply both explicitly.
if [[ -n "${TASK_REVIEW_TARGET:-}" ]]; then
  cc -std=c11 -Iebur128 "$1" ebur128/ebur128.c ebur128/ebur128/once.pthread.c \
    -pthread -lm -o "$build/probe"
else
  cc -std=c11 -I. -Iebur128 task_review/driver.c "$1" ebur128/ebur128.c \
    ebur128/ebur128/once.pthread.c -pthread -lm -o "$build/probe"
fi
"$build/probe" | tee "$build/output"
grep -Fx TASK_TARGET_OK "$build/output"
