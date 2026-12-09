#!/bin/sh
# Replay the problem uploads under ASan/UBSan, then time gzip decoding.
#   sh tools/check_uploads.sh
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/tinf-check.XXXXXX")
trap 'rm -rf "$work"' EXIT

cc -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined \
	-I"$root/src" -o "$work/cli_san" "$root/tools/inflate_cli.c" "$root"/src/*.c || exit 1
cc -O2 -I"$root/src" -o "$work/cli" "$root/tools/inflate_cli.c" "$root"/src/*.c || exit 1

echo "== uploads (ASan/UBSan)"
for f in "$root"/tools/samples/*; do
	ASAN_OPTIONS=detect_leaks=0 "$work/cli_san" "$f" 2>"$work/err" || true
	if [ -s "$work/err" ]; then
		echo "$(basename "$f"): $(grep -m1 -E 'ERROR: AddressSanitizer|runtime error|Assertion' "$work/err")"
	fi
done

echo "== gzip throughput (-O2)"
python3 "$root/tools/mkbench.py" "$work"
"$work/cli" --bench 5 "$work"/upload_*.gz
