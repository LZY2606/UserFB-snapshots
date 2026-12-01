#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
fn=task_support/baseline.cpp
temp=$(mktemp -d "${TMPDIR:-/tmp}/task-.XXXXXXXX")
trap 'rm -rf "$temp"' EXIT
c++ -std=c++17 -O2 -Isrc -Isrc/TheNextWeek "$fn" -o "$temp/check" && "$temp/check"
