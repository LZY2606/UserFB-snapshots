#!/usr/bin/env bash
# Reproduces the scoring and memory observations reported against ssimulacra2.
# usage: bash repro.sh [path/to/ssimulacra2]   (default: build/ssimulacra2)
set -euo pipefail
BIN="${1:-build/ssimulacra2}"
if [ ! -x "$BIN" ]; then
  echo "binary $BIN not found; build first:" >&2
  echo "  cmake -S src -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j4" >&2
  exit 1
fi
BIN="$(cd "$(dirname "$BIN")" && pwd)/$(basename "$BIN")"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

python3 - "$WORK" <<'EOF'
import math, random, struct, sys, os
out = sys.argv[1]

def write_ppm(path, w, h, px, maxval):
    # px: flat list of RGB samples
    fmt = 'B' if maxval < 256 else '>H'
    with open(path, 'wb') as f:
        f.write(b'P6\n%d %d\n%d\n' % (w, h, maxval))
        if maxval < 256:
            f.write(bytes(px))
        else:
            f.write(struct.pack('>%dH' % len(px), *px))

def picture(w, h):
    px = []
    for y in range(h):
        for x in range(w):
            v = 128 + 90 * math.sin(x / 9.0) * math.cos(y / 13.0)
            px += [int(v) & 255, (255 - int(v * 0.6)) & 255, (x * 2 + y) & 255]
    return px

w, h = 320, 240
p8 = picture(w, h)
write_ppm(os.path.join(out, 'photo_8bit.ppm'), w, h, p8, 255)
p16 = [v * 257 for v in p8]
write_ppm(os.path.join(out, 'photo_16bit.ppm'), w, h, p16, 65535)
# 16-bit export with a handful of samples off by one 16-bit step
rnd = random.Random(7)
q16 = list(p16)
for i in rnd.sample(range(len(q16)), 40):
    q16[i] = min(65535, q16[i] + 1)
write_ppm(os.path.join(out, 'photo_16bit_touched.ppm'), w, h, q16, 65535)
# flat gray card
write_ppm(os.path.join(out, 'card_8bit.ppm'), 64, 64, [200] * (64 * 64 * 3), 255)
write_ppm(os.path.join(out, 'card_16bit.ppm'), 64, 64, [200 * 257] * (64 * 64 * 3), 65535)

# large pair for the memory check
W, H = 2048, 1536
row = bytearray()
for x in range(W):
    row += bytes(((x * 7) & 255, (x * 3 + 40) & 255, (255 - x) & 255))
big = bytearray()
big2 = bytearray()
for y in range(H):
    if y % 16 == 0:
        r = bytes((b + y * 3) & 255 for b in row)
        r2 = bytes(b ^ ((i * 5 + y) & 3) for i, b in enumerate(r))
    big += r
    big2 += r2
for path, data in (('big_ref.ppm', big), ('big_dist.ppm', big2)):
    with open(os.path.join(out, path), 'wb') as f:
        f.write(b'P6\n%d %d\n255\n' % (W, H))
        f.write(bytes(data))
EOF

cd "$WORK"
echo "same picture, 8-bit vs 16-bit export:     $("$BIN" photo_8bit.ppm photo_16bit.ppm)"
echo "same picture, 16-bit vs 16-bit (same file): $("$BIN" photo_16bit.ppm photo_16bit.ppm)"
echo "flat gray card, 8-bit vs 16-bit:          $("$BIN" card_8bit.ppm card_16bit.ppm)"
echo "16-bit vs 16-bit with 40 samples +1/65535: $("$BIN" photo_16bit.ppm photo_16bit_touched.ppm)"

if [ "$(uname)" = "Darwin" ]; then
  /usr/bin/time -l "$BIN" big_ref.ppm big_dist.ppm > score.txt 2> time.txt
  peak=$(awk '/peak memory footprint/ {print $1}' time.txt)
  [ -n "$peak" ] || peak=$(awk '/maximum resident set size/ {print $1}' time.txt)
  echo "2048x1536 pair: score $(cat score.txt), peak memory $((peak / 1048576)) MiB"
else
  /usr/bin/time -v "$BIN" big_ref.ppm big_dist.ppm > score.txt 2> time.txt
  peak=$(awk -F: '/Maximum resident set size/ {gsub(/ /,"",$2); print $2}' time.txt)
  echo "2048x1536 pair: score $(cat score.txt), peak memory $((peak / 1024)) MiB"
fi
