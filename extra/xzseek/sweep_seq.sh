#!/bin/sh
# Sweep a directory of .xz/.lz files through xzseek-cli -t (sequential read).
# Usage: sweep_seq.sh <cli> <corpus_dir> <logfile> [window]
set -u
cli=$1
dir=$2
log=$3
win=${4:-1048576}
: > "$log"
for f in "$dir"/*.xz "$dir"/*.lz; do
	[ -e "$f" ] || continue
	name=$(basename "$f")
	out=$(ASAN_OPTIONS=detect_leaks=0:abort_on_error=0 UBSAN_OPTIONS=halt_on_error=0 \
		"$cli" -t "$f" "$win" 2>&1)
	rc=$?
	asan=$(printf '%s' "$out" | grep -c 'ERROR: AddressSanitizer\|runtime error:\|SUMMARY:')
	first=$(printf '%s' "$out" | grep -E '^[0-9]+ |xzseek-cli:|ERROR: AddressSanitizer|runtime error' | head -1)
	printf 'rc=%-3s asan=%s %-42s %s\n' "$rc" "$asan" "$name" "$first" >> "$log"
done
