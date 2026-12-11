#!/usr/bin/env bash
# 回放上传样本：用 ASan/UBSan 构建的 preview/midipreview 生成文本预览并编回二进制比对，
# 打印退出状态、耗时、最大 RSS 和预览检查结果。
# 用法: bash preview/replay.sh [样本 ...]   (默认 preview/samples/*.mid)
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="$(mktemp -d "${TMPDIR:-/tmp}/midipreview.XXXXXX")"
trap 'rm -rf "$OUT"' EXIT
BIN="$OUT/midipreview_asan"
clang++ -std=c++17 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
	-I"$ROOT/include" "$ROOT"/src/*.cpp "$ROOT/preview/midipreview.cpp" -o "$BIN" || exit 2
export ASAN_OPTIONS=detect_leaks=0
LIMIT="${PREVIEW_TIMEOUT:-5}"
if [ $# -eq 0 ]; then set -- "$ROOT"/preview/samples/*.mid; fi
crashes=0
for f in "$@"; do
	/usr/bin/time -l perl -e 'alarm shift; exec @ARGV' "$LIMIT" "$BIN" "$f" \
		> "$OUT/result.txt" 2> "$OUT/err.txt"
	rc=$?
	rss=$(awk '/maximum resident set size/ {printf "%.0f", $1/1048576}' "$OUT/err.txt")
	secs=$(awk '/ real / {print $1}' "$OUT/err.txt")
	res=$(tail -n 1 "$OUT/result.txt")
	note=""
	if [ "$rc" = 142 ]; then note="TIMEOUT(${LIMIT}s)"; crashes=$((crashes+1));
	elif grep -q -E "Sanitizer|runtime error" "$OUT/err.txt"; then
		note="CRASH $(grep -m1 -o -E 'ERROR: [A-Za-z]+Sanitizer: [a-z-]+|runtime error: .{0,50}' "$OUT/err.txt")"; crashes=$((crashes+1));
	elif [ "$rc" = 1 ]; then crashes=$((crashes+1)); fi
	printf '%-28s rc=%-4s %6ss  rss=%5s MiB  %s %s\n' "$(basename "$f")" "$rc" "$secs" "$rss" "$res" "$note"
done
echo "problems=$crashes"
