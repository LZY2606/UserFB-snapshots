#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
build=$(mktemp -d)
cleanup() {
 if [[ -f "$build/probe" ]]; then unlink "$build/probe"; fi
 rmdir "$build"
}
trap cleanup EXIT
c++ -std=c++20 -O2 -pthread -I. checks/source_probe.cpp -o "$build/probe"
"$build/probe"
