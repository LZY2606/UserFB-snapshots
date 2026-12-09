#!/bin/sh
# Build the library and time spg_get_dataset on the sample supercells.
set -e
cd "$(dirname "$0")"
make -s
python3 make_cells.py
./build/spgbench -r 3 cells/*.cell
