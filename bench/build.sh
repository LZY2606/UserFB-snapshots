#!/bin/sh
# Build libhts.a and the annot-tsv tool without optional dependencies
# (no libcurl / bz2 / lzma / libdeflate needed).
set -e
cd "$(dirname "$0")/.."
if [ ! -f config.h ]; then
    printf '#ifndef _XOPEN_SOURCE\n#define _XOPEN_SOURCE 600\n#endif\n#define HAVE_DRAND48 1\n' > config.h
fi
if [ ! -f htscodecs/htscodecs/version.h ]; then
    echo '#define HTSCODECS_VERSION_TEXT "1.6.7"' > htscodecs/htscodecs/version.h
fi
make -j"${JOBS:-4}" annot-tsv LIBS="-lz -lm" >/dev/null
