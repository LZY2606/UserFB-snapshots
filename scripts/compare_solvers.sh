#!/usr/bin/env bash
# Run one input deck with several solvers and print the final temperature
# summary, per-step iteration counts and process CPU time for each.
#   scripts/compare_solvers.sh [deck] [solver ...]
set -euo pipefail
cd "$(dirname "$0")/.."
BIN=${BIN:-_b/serial-tealeaf}
if [ ! -x "$BIN" ]; then
  cmake -S . -B _b -DMODEL=serial >/dev/null 2>&1
  cmake --build _b -j4 >/dev/null 2>&1
fi
DECK=${1:-Benchmarks/tea_bm_stiff.in}
shift || true
SOLVERS=("$@")
[ ${#SOLVERS[@]} -gt 0 ] || SOLVERS=(cg ppcg)

cells_x=$(sed -n 's/^x_cells=//p' "$DECK")
cells_y=$(sed -n 's/^y_cells=//p' "$DECK")
steps=$(sed -n 's/^end_step=//p' "$DECK")
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# a placeholder expectation makes TeaLeaf print the computed summary value
echo "$cells_x $cells_y $steps 1.0" > "$work/problems"

for s in "${SOLVERS[@]}"; do
  /usr/bin/time -p "$BIN" -i "$DECK" -s "$s" -o "$work/$s.out" -p "$work/problems" > "$work/$s.log" 2> "$work/$s.time" || true
  temp=$(sed -n 's/^ *Actual *//p' "$work/$s.log")
  cpu=$(awk '/^user|^sys/ {t += $2} END {printf "%.2f", t}' "$work/$s.time")
  echo "== $s  temperature=$temp  cpu=${cpu}s"
  grep -E "^ *(CG|Cheby|PPCG):" "$work/$s.log" | sed 's/^ */   /'
done
