#!/bin/sh
# Build the probe and compare lzma-rs against liblzma on a few generated LZMA2 samples.
set -e
cd "$(dirname "$0")/.."
cargo build --release --quiet --manifest-path tools/lzma2-probe/Cargo.toml
exec python3 scripts/compare_liblzma.py tools/lzma2-probe/target/release/lzma2-probe
