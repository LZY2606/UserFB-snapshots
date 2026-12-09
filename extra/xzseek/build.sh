#!/bin/sh
# Build liblzma (decoder only) and xzseek-cli.
#   extra/xzseek/build.sh [BUILD_DIR]
# SANITIZE=1 builds everything with AddressSanitizer and UBSan.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../.." && pwd)
out=${1:-"$here/build"}
mkdir -p "$out"
out=$(cd "$out" && pwd)

cflags="-O2 -g"
if [ "${SANITIZE:-0}" = 1 ]; then
	cflags="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined"
fi

cmake -S "$top" -B "$out/lzma" -DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_C_FLAGS="$cflags" -DBUILD_SHARED_LIBS=OFF \
	-DXZ_NLS=OFF -DXZ_DOC=OFF -DBUILD_TESTING=OFF -DXZ_THREADS=no \
	-DXZ_TOOL_XZ=OFF -DXZ_TOOL_XZDEC=OFF -DXZ_TOOL_LZMADEC=OFF \
	-DXZ_TOOL_LZMAINFO=OFF -DXZ_TOOL_SCRIPTS=OFF -DXZ_ENCODERS= \
	-DXZ_LZIP_DECODER=OFF -DXZ_MICROLZMA_DECODER=OFF \
	-DXZ_MICROLZMA_ENCODER=OFF >"$out/cmake.log"
cmake --build "$out/lzma" -j "${JOBS:-4}" >>"$out/cmake.log"

cc $cflags -I"$top/src/liblzma/api" -o "$out/xzseek-cli" \
	"$here/xzseek-cli.c" "$here/xzseek.c" "$here/xzs_block.c" "$out/lzma/liblzma.a"
echo "$out/xzseek-cli"
