#!/usr/bin/env bash
# Build the replay tool and push the sample captures through it with a few
# different read sizes.  Every slicing of a file should print the same lines.
set -eu
cd "$(dirname "$0")"
CC=${CC:-cc}
OUT=${OUT:-$(mktemp -d)}
$CC -O2 -Wall -I.. -o "$OUT/replay" replay.c ../picohttpparser.c
[ -f samples/overhead.http ] || python3 mksamples.py samples
for f in samples/mixed.http samples/telemetry.http samples/overhead.http; do
  for s in whole 4096 1 rand:64; do
    echo "--- $f  -s $s"
    "$OUT/replay" -s "$s" "$f"
  done
done
# same capture, trailer fields handed to the application instead of being dropped
for s in whole 4096 1 rand:64; do
  echo "--- samples/mixed.http  -k -s $s"
  "$OUT/replay" -k -s "$s" samples/mixed.http
done
