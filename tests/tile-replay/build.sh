#!/bin/sh
# build.sh <source root> <output dir> <asan|opt>
set -e
src=$1; out=$2; mode=$3
mkdir -p "$out/obj"
SRCS="buffers.c cfileio.c checksum.c drvrfile.c drvrmem.c drvrnet.c drvrsmem.c editcol.c edithdu.c eval_l.c eval_y.c eval_f.c fitscore.c getcol.c getcolb.c getcold.c getcole.c getcoli.c getcolj.c getcolk.c getcoll.c getcols.c getcolsb.c getcoluk.c getcolui.c getcoluj.c getkey.c group.c grparser.c histo.c iraffits.c modkey.c putcol.c putcolb.c putcold.c putcole.c putcoli.c putcolj.c putcolk.c putcoluk.c putcoll.c putcols.c putcolsb.c putcolu.c putcolui.c putcoluj.c putkey.c region.c scalnull.c wcssub.c wcsutil.c imcompress.c quantize.c ricecomp.c pliocomp.c fits_hcompress.c fits_hdecompress.c simplerng.c zcompress.c zuncompress.c swapproc.c"
DEFS="-DHAVE_STDLIB_H=1 -DHAVE_STRING_H=1 -DHAVE_MATH_H=1 -DHAVE_LIMITS_H=1 -DHAVE_UNISTD_H=1 -D_LARGEFILE_SOURCE=1 -D_FILE_OFFSET_BITS=64 -DHAVE_LIBZ=1 -DHAVE_FTRUNCATE=1 -DHAVE_LONGLONG=1 -DHAVE_FMEMOPEN=1"
if [ "$mode" = asan ]; then
  CF="-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-sanitize=function,alignment,float-cast-overflow,float-divide-by-zero"
else
  CF="-O2"
fi
echo "$CF" > "$out/cflags"
export CF DEFS src out
for f in $SRCS; do echo "$f"; done | xargs -P 8 -n 1 sh -c 'cc $CF $DEFS -w -I"$src" -c "$src/$0" -o "$out/obj/$0.o"' 
rm -f "$out/libcfitsio.a"
ar rcs "$out/libcfitsio.a" "$out"/obj/*.o
