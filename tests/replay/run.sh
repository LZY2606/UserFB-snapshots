#!/bin/sh
# Replays the problem blocks we collected under ASan/UBSan, then runs the
# decode benchmark on a normal optimised build.
set -u
cd "$(dirname "$0")/../.."
root=$(pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/rans-replay.XXXXXX")
trap 'rm -rf "$work"' EXIT

echo "== building sanitizer copy"
mkdir -p "$work/asan"
cp -R htscodecs Makefile config.h tests "$work/asan/"
make -C "$work/asan" clean >/dev/null 2>&1
make -C "$work/asan" -j4 tests/replay/replay \
    CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer" >/dev/null || exit 1

echo "== replaying samples"
for f in tests/replay/samples/*.rans; do
    ASAN_OPTIONS=detect_leaks=0 "$work/asan/tests/replay/replay" decode "$f" 2>&1 |
        grep -E "^tests/|ERROR: AddressSanitizer|runtime error|SUMMARY" | head -3
done

echo "== decode benchmark"
make -j4 tests/replay/replay >/dev/null || exit 1
./tests/replay/replay bench 2
