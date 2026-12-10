#!/usr/bin/env bash
# Builds and runs the batch de-duplication benchmark (header-only library, no install step).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT
"${CXX:-clang++}" -std=c++17 -O2 -DNDEBUG -I"$ROOT" "$ROOT/bench/dedup_bench.cc" -o "$OUT/dedup_bench" -lpthread
"$OUT/dedup_bench" "$@"
