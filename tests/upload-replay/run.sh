#!/bin/sh
# Build libpcap with ASan/UBSan and replay capture files like the upload
# service does.  usage: sh tests/upload-replay/run.sh [file ...]
# (defaults to the samples next to this script)
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
if [ -n "${REPLAY_BUILD_DIR:-}" ]; then
	B=$REPLAY_BUILD_DIR; mkdir -p "$B"
else
	B=$(mktemp -d "${TMPDIR:-/tmp}/upload-replay.XXXXXX"); trap 'rm -rf "$B"' EXIT
fi
SAN="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined"

if [ ! -f "$B/lib/libpcap.a" ]; then
	echo "building libpcap (ASan/UBSan) in $B ..."
	cmake -S "$ROOT" -B "$B/lib" -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS="$SAN" \
	    -DDISABLE_DBUS=ON -DDISABLE_RDMA=ON -DENABLE_REMOTE=OFF >"$B/cmake.log" 2>&1 &&
	cmake --build "$B/lib" -j4 --target pcap_static >"$B/build.log" 2>&1 || {
		echo "build failed, see $B"; tail -20 "$B/build.log"; exit 1; }
fi
cc $SAN -I"$ROOT" "$HERE/replay.c" "$B/lib/libpcap.a" -o "$B/replay" || exit 1

[ $# -gt 0 ] || set -- "$HERE"/samples/*
for f in "$@"; do
	ASAN_OPTIONS=detect_leaks=0:allocator_may_return_null=1 \
	    "$B/replay" "$f" 2>"$B/err.txt"
	rc=$?
	if [ $rc -ne 0 ]; then
		echo "$(basename "$f") CRASHED (exit $rc):"
		grep -m1 -E "ERROR: AddressSanitizer|runtime error|SEGV" "$B/err.txt" | sed 's/^/    /'
		grep -m4 -E "^    #[0-9]" "$B/err.txt" | sed 's/^/    /'
	fi
done
