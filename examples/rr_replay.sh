#!/bin/sh
# Build examples/rr_replay.c against a CMake build of the library and run it.
#   cmake -S . -B _b -DCARES_STATIC=ON -DCARES_SHARED=OFF -DCARES_BUILD_TOOLS=OFF -DCMAKE_BUILD_TYPE=Release
#   cmake --build _b -j4
#   sh examples/rr_replay.sh _b
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
bdir=${1:-$root/_b}
lib=$(find "$bdir" -name 'libcares.a' | head -n 1)
[ -n "$lib" ] || { echo "libcares.a not found under $bdir" >&2; exit 1; }
extra=""
[ "$(uname)" = Darwin ] && extra="-framework CoreFoundation -framework SystemConfiguration"
cc -O2 -DCARES_STATICLIB -I"$root/include" -I"$bdir" "$root/examples/rr_replay.c" "$lib" -lresolv $extra -o "$bdir/rr_replay"
"$bdir/rr_replay"
