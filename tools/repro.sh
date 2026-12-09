#!/bin/sh
# Replays what we see with shipper captures: streaming CLI vs. the in-memory API
# (lzsa -dbench uses lzsa_get_max_decompressed_size_inmem + lzsa_decompress_inmem).
set -u
cd "$(dirname "$0")/.."
W=$(mktemp -d "${TMPDIR:-/tmp}/lzsa-repro.XXXXXX")
make -s lzsa chunkpack || exit 1

python3 tools/mklog.py "$W/capture.log" --size 1500000 --seed 7
python3 tools/mklog.py "$W/plain.log" --size 1500000 --seed 8 --blob-every 0
./chunkpack -c 512 "$W/capture.log" "$W/capture.lzsa"
./chunkpack -c 512 "$W/plain.log" "$W/plain.lzsa"

for f in capture plain; do
  echo "== $f.lzsa"
  if ./lzsa -d "$W/$f.lzsa" "$W/$f.d" >/dev/null 2>&1 && cmp -s "$W/$f.d" "$W/$f.log"; then echo "streaming -d : ok"; else echo "streaming -d : FAILED"; fi
  if ./lzsa -dbench "$W/$f.lzsa" "$W/$f.m" >"$W/$f.bench" 2>&1 && cmp -s "$W/$f.m" "$W/$f.log"; then echo "in-memory    : ok"; else echo "in-memory    : FAILED ($(tail -1 "$W/$f.bench"))"; fi
done

echo "== in-memory peak RSS, plain.lzsa ($(wc -c <"$W/plain.log" | tr -d ' ') bytes out)"
if /usr/bin/time -l true >/dev/null 2>&1; then
  /usr/bin/time -l ./lzsa -dbench "$W/plain.lzsa" "$W/plain.m" 2>&1 | grep 'maximum resident'
else
  /usr/bin/time -v ./lzsa -dbench "$W/plain.lzsa" "$W/plain.m" 2>&1 | grep 'Maximum resident'
fi

echo "== damaged copies (64 KiB blocks and 512-byte blocks), ASan/UBSan build"
make -s OBJDIR="$W/obj-asan" APP="$W/lzsa-asan" CFLAGS="-O1 -g -fsanitize=address,undefined -Isrc/libdivsufsort/include -Isrc" LDFLAGS="-fsanitize=address,undefined" "$W/lzsa-asan" >/dev/null 2>&1 || { echo "asan build failed"; exit 1; }
python3 tools/mklog.py "$W/mini.log" --size 200000 --seed 9 --blob-every 0
./lzsa -f2 "$W/mini.log" "$W/mini64.lzsa" >/dev/null 2>&1
./chunkpack -c 512 "$W/mini.log" "$W/mini512.lzsa" >/dev/null
python3 tools/damage.py "$W/mini64.lzsa" "$W/dmg" --count 24 --seed 3
python3 tools/damage.py "$W/mini512.lzsa" "$W/dmg512" --count 24 --seed 4
for f in "$W"/dmg/*.lzsa "$W"/dmg512/*.lzsa; do
  b=$(basename "$(dirname "$f")")/$(basename "$f")
  "$W/lzsa-asan" -d "$f" "$f.d" >/dev/null 2>"$f.e1"; r1=$?
  "$W/lzsa-asan" -dbench "$f" "$f.m" >/dev/null 2>"$f.e2"; r2=$?
  s1=ok; [ $r1 -ne 0 ] && s1=err; grep -q Sanitizer "$f.e1" && s1=ASAN
  s2=ok; [ $r2 -ne 0 ] && s2=err; grep -q Sanitizer "$f.e2" && s2=ASAN
  same=""; if [ $s1 = ok ] && [ $s2 = ok ]; then cmp -s "$f.d" "$f.m" && same="same" || same="DIFFERENT"; fi
  printf '%-22s -d=%-4s -dbench=%-4s %s\n' "$b" "$s1" "$s2" "$same"
done
rm -rf "$W"
