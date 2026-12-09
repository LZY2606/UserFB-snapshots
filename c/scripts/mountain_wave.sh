#!/bin/bash
# Mountain gravity-wave case (DATA_SPEC_GRAVITY_WAVES) on a flat-cell grid and on a square-cell grid.
# Usage: bash scripts/mountain_wave.sh        (run from the c/ directory or anywhere)
set -e
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

run() {  # nx nz sim_time out_freq label
  make -s serial NX=$1 NZ=$2 SIM_TIME=$3 OUT_FREQ=$4 DATA_SPEC=DATA_SPEC_GRAVITY_WAVES EXTRA=-DNO_INFORM >/dev/null
  cp serial "$work/serial_$5"
  ( cd "$work" && /usr/bin/time -p ./serial_$5 > log_$5.txt 2> time_$5.txt )
  echo "== $5: nx=$1 nz=$2 sim_time=$3"
  grep -E '^(dt|d_mass|d_te)' "$work/log_$5.txt"
  awk '/^user/{u=$2} /^sys/{s=$2} END{printf "process cpu (user+sys): %.2f s\n", u+s}' "$work/time_$5.txt"
  python3 scripts/peek.py "$work/output.bin"
}

run 100 200 2   1   early
run 100 200 150 150 flat
run 200 100 150 150 square
