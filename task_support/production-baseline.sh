#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
mkdir -p "${TMPDIR}/build" && cd "${TMPDIR}/build" && "$OLDPWD/configure" --disable-shared && make -j 2 btest && if [ "$(uname -s)" = Darwin ]; then dsymutil ./btest; fi && ./btest
