#!/bin/sh
# Replay captured downlink frames under ASan/UBSan, then time the decoder (-O2).
# usage: sh tools/check_frames.sh
set -u
root="$(cd "$(dirname "$0")/.." && pwd)"
out="$(mktemp -d "${TMPDIR:-/tmp}/rs_frames.XXXXXX")"
trap 'rm -rf "$out"' EXIT
CC="${CC:-cc}"
srcs="$root/src/reed-solomon/encode.c $root/src/reed-solomon/decode.c $root/src/reed-solomon/polynomial.c $root/src/reed-solomon/reed-solomon.c"
$CC -std=c99 -O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -I"$root/include" \
    -o "$out/replay_san" "$root/tools/rs_replay.c" $srcs || exit 1
$CC -std=c99 -O2 -I"$root/include" -o "$out/replay_o2" "$root/tools/rs_replay.c" $srcs || exit 1

echo "== captured frames (ASan/UBSan)"
n=$(wc -l < "$root/tools/frames/downlink_samples.txt")
i=1
while [ "$i" -le "$n" ]; do
    sed -n "${i}p" "$root/tools/frames/downlink_samples.txt" > "$out/one.txt"
    ( ASAN_OPTIONS=detect_leaks=0 "$out/replay_san" frames "$out/one.txt" > "$out/o.txt" 2> "$out/e.txt" ) 2>/dev/null
    rc=$?
    sed "s/^frame 1 /frame $i /" "$out/o.txt"
    if [ $rc -ne 0 ]; then
        echo "   -> exit $rc"
        grep -m3 -E "ERROR: AddressSanitizer|runtime error|^    #[0-2] " "$out/e.txt" | sed 's/^/   /'
    fi
    i=$((i + 1))
done

echo "== station parameter sets (ASan/UBSan)"
while read -r line; do
    echo "$line" > "$out/p.txt"
    ( ASAN_OPTIONS=detect_leaks=0 "$out/replay_san" params "$out/p.txt" > "$out/o.txt" 2> "$out/e.txt" ) 2>/dev/null
    rc=$?
    cat "$out/o.txt"; [ $rc -ne 0 ] && { echo "   -> exit $rc"; grep -m2 -E "ERROR: AddressSanitizer|runtime error" "$out/e.txt" | sed 's/^/   /'; }
done < "$root/tools/frames/station_params.txt"

echo "== shortened downlink decode time (-O2)"
"$out/replay_o2" bench 4000
