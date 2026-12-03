#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
cc -std=c99 -Isrc tests/test1.c -o "${TMPDIR}/uthash-smoke" && "${TMPDIR}/uthash-smoke"
