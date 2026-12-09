#!/bin/sh
# Decode the upload regression samples with the allocator accounting turned on
# and print the peak heap the library reported for each one.
set -e
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../.." && pwd)
build=${BUILD_DIR:-$top/build-regress}
mkdir -p "$build"
srcs="jbig2_arith.c jbig2_arith_int.c jbig2_arith_iaid.c jbig2_huffman.c jbig2_hufftab.c
      jbig2_segment.c jbig2_page.c jbig2_symbol_dict.c jbig2_text.c jbig2_halftone.c
      jbig2_generic.c jbig2_refinement.c jbig2_mmr.c jbig2_image.c jbig2.c
      jbig2_image_pbm.c jbig2dec.c sha1.c"
(cd "$top" && ${CC:-cc} ${CFLAGS:--O2 -g} -o "$build/jbig2dec" $srcs)
for f in "$here"/*.jb2 "$top"/annex-h.jbig2; do
    printf '%-24s ' "$(basename "$f")"
    "$build/jbig2dec" -M 4000000000 -v4 --hash -o /dev/null "$f" 2>&1 \
        | grep -E "memory: limit: [^u]*peak|Hash of decoded" | sed -e "s/.*memory: //" -e "s/Hash of decoded document: /sha1=/" | tr "\\n" " "
    echo
done
