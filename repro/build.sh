#!/bin/sh
# Build libdatrie + trietool with a plain C compiler (no autotools needed).
# Output: repro/out/trietool
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
out="$here/out"
mkdir -p "$out"
cat > "$out/config.h" <<'EOF'
#define HAVE_LANGINFO_CODESET 1
#define VERSION "0.2.14"
EOF
iconv_lib=""
if [ "$(uname -s)" = "Darwin" ]; then iconv_lib="-liconv"; fi
${CC:-cc} ${CFLAGS:--O2} -I "$out" -I "$root" -o "$out/trietool" \
    "$root"/datrie/*.c "$root"/tools/trietool.c $iconv_lib
echo "built $out/trietool"
