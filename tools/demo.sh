#!/bin/sh
# Build ns3d and run a few iterations on two generated box grids
# (pure hexahedra, and a mix of tets/pyramids/prisms/hexes) from uniform flow.
set -e
cd "$(dirname "$0")/.."
make -C src -j2 >/dev/null
mkdir -p demo
cd demo
python3 ../tools/genmesh.py box_hex.ugrid 48 30 12 hex
python3 ../tools/genmesh.py box_mixed.ugrid 30 20 12 mixed 5
for g in box_hex box_mixed; do
    echo "== $g"
    ../src/ns3d $g.ugrid 5 | tr -d '\r' | grep -E 'nodes =|sum of area|preprocessing|^Itr 5|fatal|bad boundary|total:' || true
done
