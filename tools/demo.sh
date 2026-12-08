#!/bin/sh
# Shows the two symptoms reported against this build:
#  1. element positions of samples/feed.xml depend on how the bytes were sliced
#  2. a long stream that is only checked for errors keeps growing in memory,
#     and the reported error line is far from where the bad tag really is
set -e
cd "$(dirname "$0")/.."
BIN=./build/saxpos
TMP=${TMPDIR:-/tmp}/saxpos-demo.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT

$BIN samples/feed.xml > "$TMP/whole.txt"
for spec in 4096 1000 rand:4:70000; do
  $BIN --chunks "$spec" samples/feed.xml > "$TMP/sliced.txt"
  n=$(diff "$TMP/whole.txt" "$TMP/sliced.txt" | grep -c '^>' || true)
  echo "feed.xml, --chunks $spec: $n event lines differ from the one-shot parse"
done
echo
echo "64 MiB generated log, 4 KiB slices, error check only:"
$BIN --quiet --stats --synth 64 --chunks 4096
