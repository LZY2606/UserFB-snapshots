#!/bin/sh
#
# Build blzpack with AddressSanitizer and run "blzpack -d -s" on each file
# (default: corpus/*.blz), reporting how each one was handled.
#
# usage: ./replay.sh [file.blz ...]
#
set -u
cd "$(dirname "$0")"
CC=${CC:-cc}
work=$(mktemp -d "${TMPDIR:-/tmp}/blzreplay.XXXXXX")
trap 'rm -rf "$work"' EXIT

$CC -std=c99 -O1 -g -fsanitize=address -fno-omit-frame-pointer -I../include \
	-o "$work/blzpack-asan" blzpack.c parg.c ../src/brieflz.c ../src/depack.c ../src/depacks.c || exit 1

[ $# -gt 0 ] || set -- corpus/*.blz

crashed=0
for f in "$@"; do
	{ ASAN_OPTIONS=detect_leaks=0 "$work/blzpack-asan" -d -s "$f" "$work/out" >"$work/log" 2>&1; } 2>/dev/null
	rc=$?
	if grep -q 'AddressSanitizer' "$work/log"; then
		crashed=$((crashed + 1))
		echo "$f: CRASH $(grep -m1 -o 'AddressSanitizer: [a-z-]*' "$work/log")"
	elif [ $rc -eq 0 ]; then
		echo "$f: ok ($(wc -c <"$work/out" | tr -d ' ') bytes)"
	else
		echo "$f: rejected ($(head -n1 "$work/log"))"
	fi
done
echo "$# files, $crashed crashed"
