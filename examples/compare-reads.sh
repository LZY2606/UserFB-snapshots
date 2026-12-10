#!/bin/sh
# Replay the bundled captures with different read sizes.
#
#   sh examples/compare-reads.sh [capture] [chunk]
#
# Prints the difference between feeding the capture one byte per read and
# feeding it in `chunk`-byte reads (default 4096), then the CPU throughput of
# the image/clipboard capture.
set -e
cd "$(dirname "$0")/.."
capture="${1:-examples/captures/tui-sync.vte}"
chunk="${2:-4096}"
cargo build --release --offline --features ansi --example replay -q
bin=target/release/examples/replay
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
"$bin" "$capture" --bytewise > "$tmp/bytewise.log"
"$bin" "$capture" --chunk "$chunk" > "$tmp/chunk.log"
echo "== $capture: $(wc -l < "$tmp/bytewise.log") handler calls bytewise, $(wc -l < "$tmp/chunk.log") with $chunk-byte reads"
diff "$tmp/bytewise.log" "$tmp/chunk.log" | head -n 20 || true
echo "== examples/captures/imgcat.vte throughput"
"$bin" examples/captures/imgcat.vte --chunk "$chunk" --bench 20
