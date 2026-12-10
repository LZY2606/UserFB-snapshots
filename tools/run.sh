#!/bin/sh
# Rebuilds the ledger sort tool and replays the three nightly export batches.
set -e
cd "$(dirname "$0")/.."
mkdir -p build
cc -O2 -o build/recsort tools/recsort.c
./build/recsort 1500000 status 7
./build/recsort 3000000 region 11
./build/recsort 1500000 user 3
