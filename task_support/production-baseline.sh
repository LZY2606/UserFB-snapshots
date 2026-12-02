#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
cc -O2 -DMD_VERSION_MAJOR=0 -DMD_VERSION_MINOR=5 -DMD_VERSION_RELEASE=0 -Isrc src/md4c.c src/md4c-html.c src/entity.c md2html/md2html.c md2html/cmdline.c -o "${TMPDIR}/md2html" && printf "%s\n" "A **strong** word." | "${TMPDIR}/md2html" | grep "<strong>strong</strong>"
