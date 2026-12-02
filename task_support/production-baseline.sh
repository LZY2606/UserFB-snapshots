#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
cmake -S . -B "${TMPDIR}/build" -DMI_BUILD_SHARED=OFF -DMI_BUILD_OBJECT=OFF -DMI_OVERRIDE=OFF -DMI_STATS=ON && cmake --build "${TMPDIR}/build" -j 2 && ctest --test-dir "${TMPDIR}/build" -R "^test-api" --output-on-failure
