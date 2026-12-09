#!/bin/bash
# Feed generated config streams of growing size through run-chunked
# (4 KiB per read, like our socket reader) and report peak RSS.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)
build=${BUILD_DIR:-$root/_b}
if [ ! -x "$build/run-chunked" ]; then
    cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release >/dev/null
    cmake --build "$build" -j2 --target run-chunked >/dev/null
fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for mib in ${SIZES:-1 4 8}; do
    python3 "$root/tests/gen-config-stream.py" "$work/s.yaml" "$mib"
    "$build/run-chunked" "$work/s.yaml" "${CHUNK:-4096}" > "$work/events.txt" 2> "$work/summary.txt" || true
    printf '%2s MiB  %s  last: %s\n' "$mib" "$(cat "$work/summary.txt")" "$(tail -1 "$work/events.txt")"
done
