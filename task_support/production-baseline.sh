#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
cmake -S . -B "${TMPDIR}/build" -DBUILD_WASI=none && cmake --build "${TMPDIR}/build" -j 2 && "${TMPDIR}/build/wasm3" --func fib test/lang/fib32.wasm 8 2>&1 | grep -F "Result: 21"
