#!/usr/bin/env bash
# Build the stand-alone soil column driver and run the bundled cases.
# Each case is compared against bench/ref/<case>.ref and the cost of the
# run is reported (retired instructions on macOS, user time elsewhere).
set -euo pipefail
cd "$(dirname "$0")"
make -s frost_column
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
for c in ${CASES:-autumn18_3h spring50_daily}; do
    if [ "$(uname)" = Darwin ]; then
        /usr/bin/time -l ./frost_column "$c.case" > "$out/$c.txt" 2> "$out/$c.time"
        cost="$(awk '/instructions retired/{print $1}' "$out/$c.time") instructions retired"
    else
        /usr/bin/time -f '%U s user' ./frost_column "$c.case" > "$out/$c.txt" 2> "$out/$c.time"
        cost=$(tail -1 "$out/$c.time")
    fi
    echo "== $c: $(tail -1 "$out/$c.txt")"
    echo "   cost: $cost"
    echo "   $(python3 compare.py "ref/$c.ref" "$out/$c.txt")"
done
