#!/usr/bin/env bash
# Build the command line tool, generate the sample parts and decimate them,
# printing time and memory for each run.
set -euo pipefail
cd "$(dirname "$0")/.."
make release >/dev/null
out="${1:-$(mktemp -d)}"
python3 bench/make_parts.py "$out"
for m in washer:0.3 scan:0.25 ../data/bunny:0.1; do
  name="${m%%:*}"; ratio="${m##*:}"
  case "$name" in ../*) in="$name.obj" ;; *) in="$out/$name.obj" ;; esac
  echo "== $(basename "$name") (ratio $ratio)"
  if [ "$(uname)" = Darwin ]; then
    /usr/bin/time -l ./simplify "$in" "$out/$(basename "$name").simplified.obj" "$ratio" 2>&1 \
      | grep -E '^(Input|Output)|real|maximum resident'
  else
    /usr/bin/time -v ./simplify "$in" "$out/$(basename "$name").simplified.obj" "$ratio" 2>&1 \
      | grep -E '^(Input|Output)|Elapsed|Maximum resident'
  fi
done
