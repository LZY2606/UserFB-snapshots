#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-baseline}" in
 baseline) exec bash task_image/baseline.sh ;;
 target) ;;
 *) exit 64 ;;
esac
for file in src/nsvg_image.h src/nsvg_image.c checks/image_viewport.c; do
 test -s "$file" || { echo "missing production or test file: $file" >&2; exit 2; }
done
build=$(mktemp -d "${TMPDIR:-/tmp}/task_image_build.XXXXXX")
cleanup() {
 if [[ -f "$build/check" ]]; then unlink "$build/check"; fi
 rmdir "$build"
}
trap cleanup EXIT
cc -std=c11 -O2 -I. src/nsvg_image.c checks/image_viewport.c -lm -o "$build/check"
"$build/check"
