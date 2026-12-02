#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
baseline_tmp=$(mktemp -d "${TMPDIR:-/tmp}/task-baseline.XXXXXX")
export TMPDIR="$baseline_tmp"
trap 'rm -rf "$baseline_tmp"' EXIT
printf "%s\n" "unsigned increment(unsigned x) { return x+1; }" > "${TMPDIR}/increment.c"
if [ "$(uname -s)" = Darwin ]; then
  cc -target x86_64-apple-macos11 -c -O2 "${TMPDIR}/increment.c" -o "${TMPDIR}/increment.o"
  otool -X -s __TEXT __text "${TMPDIR}/increment.o" | awk "{\$1=\"\"; print}" | xxd -r -p > "${TMPDIR}/code.bin"
else
  cc -c -O2 "${TMPDIR}/increment.c" -o "${TMPDIR}/increment.o"
  objcopy -O binary -j .text "${TMPDIR}/increment.o" "${TMPDIR}/code.bin"
fi
cc -Iinclude src/*.c examples/linux/main.c -o "${TMPDIR}/diStorm"
"${TMPDIR}/diStorm" -b64 "${TMPDIR}/code.bin" | grep -E "LEA|ADD"
