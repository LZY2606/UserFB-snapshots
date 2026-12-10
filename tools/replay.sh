#!/bin/sh
# Build the library with the release flags and replay the aggregator workload.
# Extra arguments are passed through: [rounds] [shards_per_round] [samples_per_shard] [seed]
set -e
root="$(cd "$(dirname "$0")/.." && pwd)"
out="$(mktemp -d "${TMPDIR:-/tmp}/circllhist-replay.XXXXXX")"
trap 'rm -rf "$out"' EXIT
${CC:-cc} -O2 -DNDEBUG -w -I"$root/src" -o "$out/aggregate_replay" \
  "$root/tools/aggregate_replay.c" "$root/src/circllhist.c" "$root/src/dcdflib.c" "$root/src/ipmpar.c" -lm
"$out/aggregate_replay" "$@"
