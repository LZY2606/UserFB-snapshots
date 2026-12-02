#!/usr/bin/env bash
set -eu
target="${1:-task_support/baseline.cpp}"
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
c++ -std=c++17 -O2 -I . "$target" -o "$out/glm-test"
"$out/glm-test"
