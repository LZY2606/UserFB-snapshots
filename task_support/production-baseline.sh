#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
c++ -std=c++14 -O2 -Iinclude test/our_variant_hello_world.cpp -o "${TMPDIR}/variant-smoke" && "${TMPDIR}/variant-smoke"
printf '%s\n' 'TASK_BASELINE_PASSED'
