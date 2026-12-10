#!/bin/sh
# Build qs (serial, no MPI/OpenMP) and run the two fine-group fuel decks.
# Lines containing ERROR are counted, not kept.
here=$(cd "$(dirname "$0")" && pwd)
src="$here/../../src"
(cd "$src" && make -j4 CXX=${CXX:-c++} CXXFLAGS='-O2 -std=c++11' CPPFLAGS= LDFLAGS= >/dev/null 2>&1) || { echo "build failed"; exit 1; }
for deck in fuel60_cut10 fuel60_fine; do
  log=$(mktemp "${TMPDIR:-/tmp}/qs_${deck}.XXXXXX")
  echo "== $deck"
  /usr/bin/time -p "$src/qs" -i "$here/$deck.inp" 2>&1 \
    | awk -v lf="$log" '/ERROR/ {e++; if (e <= 3) print "   " $0; next} {print > lf} END {print "   lines containing ERROR: " e+0}'
  grep -A4 '^cycle  ' "$log" | cut -c1-170
  grep -E '^(user|real) ' "$log"
  grep -E 'PASS|FAIL' "$log"
  echo "   full log (without ERROR lines): $log"
done
