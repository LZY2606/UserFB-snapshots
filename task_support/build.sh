# Sourced by run.sh; explicit scalar-only source closure, no package discovery.
mkdir -p .task-build
task_obj=$(mktemp -d .task-build/objects.XXXXXX)
mkdir -p "$task_obj/include/ogg"
cat > "$task_obj/include/ogg/config_types.h" <<'TYPES'
#ifndef OGG_CONFIG_TYPES_H
#define OGG_CONFIG_TYPES_H
#include <stdint.h>
typedef int16_t ogg_int16_t;
typedef uint16_t ogg_uint16_t;
typedef int32_t ogg_int32_t;
typedef uint32_t ogg_uint32_t;
typedef int64_t ogg_int64_t;
typedef uint64_t ogg_uint64_t;
#endif
TYPES
task_flags="-std=c99 -O1 -I. -Iinclude -Ilib -Ivendor/ogg/include -I$task_obj/include"
for task_src in apiwrapper bitpack dequant fragment idct info internal state quant analyze fdct encfrag encapiwrapper encinfo encode enquant huffenc mathops mcenc rate tokenize decapiwrapper decinfo decode huffdec; do
  cc $task_flags -c "lib/$task_src.c" -o "$task_obj/$task_src.o"
done
for task_src in bitwise framing; do
  cc $task_flags -c "vendor/ogg/src/$task_src.c" -o "$task_obj/ogg_$task_src.o"
done
ar rcs "$task_obj/libcodec.a" "$task_obj/"*.o
cc $task_flags task_support/baseline.c "$task_obj/libcodec.a" -lm -o .task-build/baseline
cc -std=c99 -O1 task_support/mutate.c -o "$task_obj/mutate"
