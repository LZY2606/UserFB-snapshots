#!/bin/sh
# Builds zipcat twice (optimized and ASan/UBSan), then
#  1. streams a generated 4 MiB log entry in 64 KiB windows and, for comparison,
#     in a single window;
#  2. replays an uploaded archive that came back from production.
set -eu
root="$(cd "$(dirname "$0")/.." && pwd)"
out="$root/build/repro"
mkdir -p "$out"
CC="${CC:-cc}"
flags="-Wno-implicit-function-declaration -D_FILE_OFFSET_BITS=64 -I$root/src"
$CC -O2 $flags "$root/cmd/zipcat.c" "$root/src/zip.c" -o "$out/zipcat"
$CC -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all $flags \
    "$root/cmd/zipcat.c" "$root/src/zip.c" -o "$out/zipcat-asan"

python3 - "$out/sample.zip" <<'PY'
import sys, zipfile, random
r = random.Random(7)
words = [b"GET", b"/api/v1/items", b"200", b"304", b"user=", b"ms", b"\n"]
buf = b" ".join(r.choice(words) for _ in range(900000))[: 4 << 20]
with zipfile.ZipFile(sys.argv[1], "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr("logs/access.log", buf)
PY

t() { python3 -c 'import time,subprocess,sys;s=time.time();r=subprocess.run(sys.argv[1:]).returncode;print("  %.3fs (exit %d)"%(time.time()-s,r))' "$@"; }
"$out/zipcat" >/dev/null 2>&1 || true   # first exec of a fresh binary is slow on macOS
"$out/zipcat-asan" >/dev/null 2>&1 || true
echo "== 64 KiB windows"
t "$out/zipcat" -n -w 65536 "$out/sample.zip"
echo "== one 8 MiB window"
t "$out/zipcat" -n -w 8388608 "$out/sample.zip"
echo "== uploaded archive under ASan/UBSan"
t "$out/zipcat-asan" -n "$root/test/data/upload-0412.zip"
