#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
    c++ -std=c++17 -O2 -pthread -Impegts -Iunit_tests task_support/baseline.cpp mpegts/*.cpp       unit_tests/unit_test_{1,5,6,8}.cpp -o "$out/mux"
"$out/mux"
