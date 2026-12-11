#!/bin/sh
# Builds libnng (static) and the rx_replay demo into ${BUILD_DIR:-build}.
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B=${BUILD_DIR:-$ROOT/build}
cmake -S "$ROOT" -B "$B" -DBUILD_SHARED_LIBS=OFF -DNNG_TESTS=OFF \
    -DNNG_TOOLS=OFF -DNNG_ENABLE_HTTP=OFF -DNNG_TRANSPORT_WS=OFF \
    -DNNG_ENABLE_TLS=OFF
cmake --build "$B" -j4 --target nng
mkdir -p "$B/rx_replay"
cc -O2 -g -I"$ROOT/include" "$ROOT/demo/rx_replay/rx_replay.c" "$B/libnng.a" \
    -lpthread -o "$B/rx_replay/rx_replay"
echo "built $B/rx_replay/rx_replay"
