#!/bin/sh
# Replay every capture under samples/ and summarize the outcome.
# Each samples/<name>.bin has a matching <name>.cap with the decoder's
# dynamic table capacity.
set -e
cd "$(dirname "$0")"
make -s qpack-replay
for bin in samples/*.bin; do
    name=$(basename "$bin" .bin)
    cap=$(cat "samples/$name.cap")
    out=$(./qpack-replay -s "$cap" "$bin" 2>.stats) || true
    nblocks=$(printf '%s\n' "$out" | grep -c '^# stream [0-9]*$' || true)
    status=$(printf '%s\n' "$out" | grep '^# connection error' || echo ok)
    printf '%-28s cap=%-6s decoded=%-3s %-44s %s\n' "$name" "$cap" \
        "$nblocks" "$status" "$(cat .stats)"
done
rm -f .stats
