#!/bin/sh
# Short hydrostatic tank run; boundary preprocessing time is printed by the simulator.
set -e
cd "$(dirname "$0")"
out=$(mktemp -d)
cp tank_demo.json UnitBox.obj "$out/"
OMP_NUM_THREADS=${OMP_NUM_THREADS:-1} ../bin/SPHSimulator --no-gui --output-dir "$out/out" "$out/tank_demo.json"
echo "output: $out"
