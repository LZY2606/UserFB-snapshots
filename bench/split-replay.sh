#!/bin/sh
# Replay a recorded stream through apps/json_parse with different read sizes
# and compare against the default (32 KiB) read size; then report peak RSS
# for a large, fully \u-escaped payload read 4 KiB at a time.
#
# usage: bench/split-replay.sh [file] [max-read-size]
set -u
top=$(cd "$(dirname "$0")/.." && pwd)
build=${BUILD_DIR:-$top/build-replay}
input=${1:-$top/bench/data/toolcalls.ndjson}
maxbs=${2:-64}

if [ ! -x "$build/apps/json_parse" ]; then
	cmake -S "$top" -B "$build" -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF >/dev/null || exit 1
	cmake --build "$build" --target json_parse -j 4 >/dev/null || exit 1
fi
jp="$build/apps/json_parse"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/jcreplay.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

"$jp" -N -F 0 "$input" >"$tmp/ref.out" 2>"$tmp/ref.err"
echo "reference (32768-byte reads): $(wc -l <"$tmp/ref.out" | tr -d ' ') values; $(grep -h 'Failed' "$tmp/ref.err" || echo 'no error')"

ndiff=0
bs=1
while [ "$bs" -le "$maxbs" ]; do
	"$jp" -N -F 0 -B "$bs" "$input" >"$tmp/out" 2>"$tmp/err"
	if cmp -s "$tmp/out" "$tmp/ref.out" && cmp -s "$tmp/err" "$tmp/ref.err"; then
		:
	else
		ndiff=$((ndiff + 1))
		echo "read size $bs: differs -- $(wc -l <"$tmp/out" | tr -d ' ') values; $(grep -h 'Failed' "$tmp/err" || echo 'no error')"
	fi
	bs=$((bs + 1))
done
echo "read sizes 1..$maxbs: $ndiff differ from the reference"

python3 - "$tmp/big.json" <<'PY'
import sys
unit = '\\u003c\\u002f\\u0074\\u0064\\u003e'
with open(sys.argv[1], 'w') as f:
    f.write('{"html":"' + unit * 1200000 + '"}')
PY
sz=$(wc -c <"$tmp/big.json" | tr -d ' ')
"$jp" -n -B 4096 "$tmp/big.json" 2>"$tmp/mem.err"
echo "escaped payload: $sz bytes, $(grep maxrss "$tmp/mem.err" | tail -1)"
