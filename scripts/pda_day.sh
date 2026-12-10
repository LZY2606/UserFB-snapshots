#!/usr/bin/env bash
# Builds runepanet (if needed) and runs a 24 h extended-period simulation,
# then summarises the hydraulic status lines of the report.
# usage: scripts/pda_day.sh [network.inp]   (default: example-networks/Net3_pda.inp)
set -euo pipefail
cd "$(dirname "$0")/.."
INP=${1:-example-networks/Net3_pda.inp}
BUILD=${BUILD_DIR:-_b}
if [ ! -x "$BUILD/bin/runepanet" ]; then
  cmake -S . -B "$BUILD" -DCMAKE_BUILD_TYPE=Release >/dev/null 2>&1
  cmake --build "$BUILD" -j2 >/dev/null 2>&1
fi
RPT=$(mktemp "${TMPDIR:-/tmp}/pda_day.XXXXXX")
trap 'rm -f "$RPT"' EXIT
"$BUILD/bin/runepanet" "$INP" "$RPT" >/dev/null || true
awk '
  /Balanced after/   { n++; t += $(NF-1) }
  /Unbalanced after/ { n++; u++; for (i=1;i<=NF;i++) if ($i=="after") t += $(i+1) }
  END { printf "periods=%d total_trials=%d avg_trials=%.2f unbalanced=%d\n", n, t, (n?t/n:0), u }
' "$RPT"
grep -A12 "Hydraulic Flow Balance" "$RPT" || true
