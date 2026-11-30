#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
build=$(mktemp -d "${TMPDIR:-/tmp}/task_image_baseline.XXXXXX")
cleanup() {
 if [[ -f "$build/probe" ]]; then unlink "$build/probe"; fi
 rmdir "$build"
}
trap cleanup EXIT
cc -std=c11 -O2 -I. checks/source_probe.c -lm -o "$build/probe"
"$build/probe"
