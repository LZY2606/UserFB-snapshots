#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
inputs=task_support/baseline.cpp

c++ -std=c++17 -I. $inputs iir/*.cpp -o "$out/check"
"$out/check"
