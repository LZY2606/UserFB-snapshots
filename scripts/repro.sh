#!/bin/sh
# 复现：构建 woff2_decompress，逐个解 samples/ 下的文件，打印退出码与峰值内存
set -e
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
if [ ! -x _b/woff2_decompress ]; then
  cmake -S . -B _b -DCMAKE_BUILD_TYPE=Release >/dev/null
  cmake --build _b -j2 --target woff2_decompress >/dev/null
fi
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
for f in samples/*.woff2; do
  name="$(basename "$f")"
  cp "$f" "$work/$name"
  set +e
  /usr/bin/time -l _b/woff2_decompress "$work/$name" 2>"$work/err"
  rc=$?
  set -e
  rss=$(awk '/maximum resident set size/ {print $1}' "$work/err")
  out="$work/${name%.woff2}.ttf"
  if [ $rc -eq 0 ] && [ -f "$out" ]; then
    printf '%-20s exit=%d  out=%d bytes  max_rss=%d KiB\n' "$name" $rc "$(wc -c <"$out")" $((rss / 1024))
  else
    printf '%-20s exit=%d  (no output)  max_rss=%d KiB\n' "$name" $rc $((rss / 1024))
  fi
done
