#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
cmake -S . -B "${TMPDIR}/build" -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_UNITTESTS=ON -DCMAKE_C_FLAGS=-D__STDC_WANT_LIB_EXT1__=0 && cmake --build "${TMPDIR}/build" -j 2 && "${TMPDIR}/build/unittests/safestring_test"
