#!/bin/sh
# Build tgunzip twice (ASan/UBSan and -O2), replay the bad-input corpus
# and decompress one large generated .gz, reporting exit codes, sanitizer
# hits, peak RSS and retired instructions.
# Usage: sh tests/stream-check.sh   (from the repository root)
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d "${TMPDIR:-/tmp}/uzlib-check.XXXXXX")
trap 'rm -rf "$T"' EXIT
CC=${CC:-cc}

cd "$ROOT" || exit 1
$CC -O1 -g -w -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -I src src/*.c examples/tgunzip/*.c -o "$T/tgunzip_san" || exit 1
$CC -O2 -w -I src src/*.c examples/tgunzip/*.c -o "$T/tgunzip" || exit 1

echo "== bad inputs (tests/decomp-bad-inputs) =="
total=0; zero=0; san=0
for f in tests/decomp-bad-inputs/*/*; do
    total=$((total + 1))
    ASAN_OPTIONS=detect_leaks=0 "$T/tgunzip_san" "$f" "$T/out" >"$T/log" 2>&1
    rc=$?
    if grep -q -e AddressSanitizer -e 'runtime error' "$T/log"; then
        san=$((san + 1)); echo "sanitizer: $f"
    elif [ $rc -eq 0 ]; then
        zero=$((zero + 1)); echo "exit 0:    $f"
    fi
done
echo "$total files, $zero exited 0, $san sanitizer reports"

echo
echo "== large file =="
seq 1 6000000 | gzip -6 > "$T/big.gz"
ls -l "$T/big.gz" | awk '{print "compressed bytes:", $5}'
/usr/bin/time -l "$T/tgunzip" "$T/big.gz" "$T/big.out" >/dev/null 2>"$T/time" || \
    /usr/bin/time -v "$T/tgunzip" "$T/big.gz" "$T/big.out" >/dev/null 2>"$T/time"
seq 1 6000000 | cmp -s - "$T/big.out" && echo "output: identical to source" || echo "output: MISMATCH"
grep -i -e 'maximum resident' -e 'instructions retired' -e 'user' "$T/time"
