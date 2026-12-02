#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
    export CTEST_OUTPUT_ON_FAILURE=1
    cmake -S . -B "$out" -DTINYH264_BUILD_TESTS=ON
    cmake --build "$out" --target test_nal test_decode_multiref test_decode_multiframe -j 3
    ctest --test-dir "$out" --output-on-failure -R '^(test_nal|test_decode_multiref|test_decode_multiframe)$'
