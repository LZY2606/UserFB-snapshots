#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
"$W/dump_orig" "$W/corpus.txt" > "$W/s_orig.txt" 2>"$W/e_orig.txt"
"$W/dump_new"  "$W/corpus.txt" > "$W/s_new.txt"  2>"$W/e_new.txt"
cat "$W/e_orig.txt" "$W/e_new.txt"
wc -l "$W/s_orig.txt" "$W/s_new.txt"
cmp "$W/s_orig.txt" "$W/s_new.txt" && echo "STREAM IDENTICAL" || echo "STREAM DIFFERS"
