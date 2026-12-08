#!/bin/sh
# Replay the sample streams in test/samples through the incremental decoder
# (built with AddressSanitizer + UndefinedBehaviorSanitizer) using several
# sink/poll buffer geometries, then decode a large generated log with the
# command line tool and report its peak memory.
#
# Sample names are NAME.wWlL.hs; if NAME.txt exists it is the expected output.

B=build/replay
mkdir -p "$B"
ASAN_OPTIONS=${ASAN_OPTIONS:-abort_on_error=0:exitcode=86}
UBSAN_OPTIONS=${UBSAN_OPTIONS:-halt_on_error=1:abort_on_error=0:exitcode=87}
export ASAN_OPTIONS UBSAN_OPTIONS
CC=${CC:-cc}
SAN="-fsanitize=address,undefined -fno-omit-frame-pointer -g -O1"
$CC -std=c99 $SAN -Iinclude -Isrc -DHEATSHRINK_DYNAMIC_ALLOC=1 \
    -o "$B/hs_replay" test/hs_replay.c src/heatshrink_decoder.c || exit 2

# IBS SINK OUT
GEOMS="256:4096:4096 64:1:3 32:7:1 256:509:5"
fail=0
for f in test/samples/*.hs; do
    base=$(basename "$f" .hs)
    name=${base%.*}
    params=${base##*.}
    w=$(echo "$params" | sed 's/^w\([0-9]*\)l.*/\1/')
    l=$(echo "$params" | sed 's/.*l\([0-9]*\)$/\1/')
    exp=""
    [ -f "test/samples/$name.txt" ] && exp="test/samples/$name.txt"
    for g in $GEOMS; do
        set -- $(echo "$g" | tr ':' ' ')
        printf '%-26s ibs=%-4s sink=%-5s out=%-5s ' "$base" "$1" "$2" "$3"
        "$B/hs_replay" "$w" "$l" "$1" "$2" "$3" "$f" $exp 2>"$B/err.txt"
        rc=$?
        if grep -q -E "ERROR: AddressSanitizer|runtime error:" "$B/err.txt"; then
            echo "  sanitizer: $(grep -m1 -E 'ERROR: AddressSanitizer|runtime error:' "$B/err.txt" | sed 's/^.*\(AddressSanitizer\|runtime error\)/\1/')"
            fail=1
        elif [ $rc -gt 1 ]; then
            echo "  exited with status $rc"
            fail=1
        fi
    done
done

# Peak memory of `heatshrink -d` on a ~24 MiB log.
make -s build/heatshrink || exit 2
if [ ! -f "$B/big.w11l4.hs" ]; then
    awk 'BEGIN { srand(7); for (i = 0; i < 480000; i++)
        printf "%010d node-%02d temp=%d.%d rpm=%d state=%s\n", 1700000000 + 3 * i,
            int(rand() * 40), 18 + int(rand() * 70), int(rand() * 10),
            int(rand() * 4000), (rand() < 0.8 ? "ok" : "warn") }' > "$B/big.log"
    build/heatshrink -e -w 11 -l 4 "$B/big.log" "$B/big.w11l4.hs"
fi
if /usr/bin/time -l true >/dev/null 2>&1; then
    /usr/bin/time -l build/heatshrink -d -w 11 -l 4 "$B/big.w11l4.hs" "$B/big.out" 2>"$B/time.txt"
    rss=$(awk '/maximum resident set size/ { print $1 }' "$B/time.txt")
else
    /usr/bin/time -v build/heatshrink -d -w 11 -l 4 "$B/big.w11l4.hs" "$B/big.out" 2>"$B/time.txt"
    rss=$(awk -F: '/Maximum resident set size/ { print $2 * 1024 }' "$B/time.txt")
fi
cmp -s "$B/big.log" "$B/big.out" && same=identical || same=DIFFERENT
echo "heatshrink -d on $(wc -c < "$B/big.log" | tr -d ' ') byte log: output $same, peak RSS $(awk -v r="$rss" 'BEGIN { printf "%.1f MiB", r / 1048576 }')"
exit $fail
