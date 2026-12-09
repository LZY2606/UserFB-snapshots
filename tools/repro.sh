#!/usr/bin/env bash
# Build the CLI and replay the three situations reported by the analytics team.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
build="${BUILD_DIR:-$root/build}"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$build" -j 4 >/dev/null
rf="$build/ranger"
gen="python3 $root/tools/gen_data.py"

fit() { # data mode prefix
  "$rf" --file "$1" --depvarname y --treetype 3 --ntree 100 --impmeasure "$2" \
    --seed 42 --nthreads 1 --outprefix "$3" --verbose | grep "OOB prediction error"
  head -n 6 "$3.importance" | tr '\n' ' '; echo
}

echo "== 1500 x 12, response as measured"
$gen 1500 12 "$work/base.dat" --seed 3
fit "$work/base.dat" 3 "$work/base"
echo "== same table, response in a unit 2^30 times smaller"
$gen 1500 12 "$work/small.dat" --seed 3 --scale 9.313225746154785e-10
fit "$work/small.dat" 3 "$work/small"
echo "== same table, response plus a 1e9 baseline"
$gen 1500 12 "$work/shift.dat" --seed 3 --shift 1e9
fit "$work/shift.dat" 3 "$work/shift"

echo "== wide table 2000 x 1000, extra cost of permutation importance (single thread)"
$gen 2000 1000 "$work/wide.dat" --seed 5
measure() {
  if /usr/bin/time -l true >/dev/null 2>&1; then
    /usr/bin/time -l "$rf" --file "$work/wide.dat" --depvarname y --treetype 3 --ntree 60 \
      --impmeasure "$1" --seed 42 --nthreads 1 --outprefix "$work/wide" 2>&1 >/dev/null \
      | awk '/instructions retired/ {print $1}'
  else
    /usr/bin/time -f "%U %S" "$rf" --file "$work/wide.dat" --depvarname y --treetype 3 --ntree 60 \
      --impmeasure "$1" --seed 42 --nthreads 1 --outprefix "$work/wide" 2>&1 >/dev/null \
      | awk '{print $1 + $2}'
  fi
}
off=$(measure 0); on=$(measure 3)
echo "without importance: $off   with permutation importance: $on   (instructions retired, or CPU seconds)"
