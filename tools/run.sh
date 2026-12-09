#!/bin/sh
# Build and run the event-batch comparator count report.
set -e
cd "$(dirname "$0")"
out="${TMPDIR:-/tmp}/eventsort.$$"
${CC:-cc} -O2 -w -I../src eventsort.c -o "$out" -lm
"$out"
rm -f "$out"
