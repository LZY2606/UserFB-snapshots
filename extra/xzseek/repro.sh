#!/bin/sh
# Reproduce the reports about xzseek:
#   1. files from samples/ that "xz -t" rejects, read with xzseek-cli -t
#      (built with ASan/UBSan)
#   2. peak memory of a single 64 KiB random read from a big one-Block file
# Usage: extra/xzseek/repro.sh   (needs cmake, cc, python3)
set -u
here=$(cd "$(dirname "$0")" && pwd)
out="$here/build"
mkdir -p "$out"

SANITIZE=1 "$here/build.sh" "$out/asan" >/dev/null || exit 1
"$here/build.sh" "$out/plain" >/dev/null || exit 1

echo "== samples (xzseek-cli -t, ASan build)"
for f in "$here"/samples/*.xz; do
	res=$(ASAN_OPTIONS=detect_leaks=0 "$out/asan/xzseek-cli" -t "$f" 2>&1 \
		| grep -E '^[0-9]+ |xzseek-cli:|ERROR: AddressSanitizer|runtime error' \
		| head -1)
	printf '%-28s %s\n' "$(basename "$f")" "$res"
done

echo "== 24 MiB single-Block file, one 64 KiB read"
big="$out/big.xz"
if [ ! -f "$big" ]; then
	python3 -c 'import lzma, random, sys
d = random.Random(7).randbytes(12 << 20).hex().encode()
open(sys.argv[1], "wb").write(lzma.compress(d, format=lzma.FORMAT_XZ, preset=1))' "$big"
fi
/usr/bin/time -l "$out/plain/xzseek-cli" "$big" 20000000 65536 2>"$out/time.txt" | wc -c
grep 'maximum resident' "$out/time.txt"
