#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-baseline}" in
 baseline) exec bash task_patch/baseline.sh ;;
 target) ;;
 *) exit 64 ;;
esac
for file in tiny_bvh_brush.h tiny_bvh_brush.cpp checks/brush_sweep.cpp; do
 test -s "$file" || { echo "missing production or test file: $file" >&2; exit 2; }
done
build=$(mktemp -d)
cleanup() {
 if [[ -f "$build/check" ]]; then unlink "$build/check"; fi
 rmdir "$build"
}
trap cleanup EXIT
c++ -std=c++20 -O2 -pthread -I. tiny_bvh_brush.cpp checks/brush_sweep.cpp -o "$build/check"
"$build/check"
