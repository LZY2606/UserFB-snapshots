#!/usr/bin/env bash
# Build and run a few closed-domain cases, print the conservation lines,
# then time one longer density-current run.
set -euo pipefail
cd "$(dirname "$0")/.."
OUT=build/drift_check
mkdir -p "$OUT"
run_case() {   # label spec nx nz sim_time
  local exe="$OUT/$1"
  make -s EXE="$exe" NX="$3" NZ="$4" SIM_TIME="$5" OUT_FREQ="$5" DATA_SPEC="$2"
  echo "== $1: $2 nx=$3 nz=$4 sim_time=$5"
  (cd "$OUT" && "./$1" | grep -E '^(d_mass|d_rhot|d_te|max)')
}
run_case dc   DATA_SPEC_DENSITY_CURRENT 100 50 900
run_case coll DATA_SPEC_COLLISION       100 50 600
run_case th   DATA_SPEC_THERMAL         100 50 600

make -s EXE="$OUT/perf" NX=200 NZ=100 SIM_TIME=300 OUT_FREQ=100 DATA_SPEC=DATA_SPEC_DENSITY_CURRENT
echo "== perf: density current nx=200 nz=100 sim_time=300"
(cd "$OUT" && /usr/bin/time -l ./perf 2>&1 >/dev/null | grep -E 'real|instructions retired|cycles elapsed')
