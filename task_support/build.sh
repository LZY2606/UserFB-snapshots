#!/bin/bash
set -euo pipefail
mkdir -p .task-build/aften .task-build/decoder .task-build/config
cat > .task-build/config/config.h <<'CONFIG'
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define WORDS_BIGENDIAN 1
#endif
CONFIG
for file in libaften/*.c; do
  cc -std=gnu99 -O2 -DMAX_NUM_THREADS=1 -DHAVE_INTTYPES_H -I. -Ilibaften -c "$file" -o ".task-build/aften/$(basename "${file%.c}").o"
done
ar rcs .task-build/libaften.a .task-build/aften/*.o
for file in vendor/a52dec/liba52/*.c; do
  cc -std=gnu99 -O2 -I.task-build/config -Ivendor/a52dec/include -c "$file" -o ".task-build/decoder/$(basename "${file%.c}").o"
done
ar rcs .task-build/liba52.a .task-build/decoder/*.o
cc -std=gnu99 -O2 -I. -Ilibaften -Ivendor/a52dec/include -Ivendor/a52dec/liba52 task_support/baseline.c .task-build/libaften.a .task-build/liba52.a -lm -o .task-build/baseline
cc -std=gnu99 -O2 -DMAX_NUM_THREADS=1 -DHAVE_INTTYPES_H -I. -Ilibaften -Ivendor/a52dec/include -Ivendor/a52dec/liba52 examples/coupling_encode.c .task-build/libaften.a .task-build/liba52.a -lm -o .task-build/coupling_example
