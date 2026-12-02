#!/bin/bash
set -euo pipefail
cc -std=c99 -O2 -I. -Icommon -Idec -include dec/push_decoder.h -c dec/push_decoder.c -o .task-build/push_decoder.o
objects=(.task-build/push_decoder.o)
while IFS= read -r src; do
    test -s "${src%.c}.o"
    objects+=("${src%.c}.o")
done < <(find dec -maxdepth 1 -name '*.c' ! -name maindec.c ! -name push_decoder.c | sort)
while IFS= read -r obj; do objects+=("$obj"); done < <(find common -maxdepth 1 -name '*.o' | sort)
ar rcs .task-build/libdecode.a "${objects[@]}"
cc -std=c99 -O2 -I. -Icommon -Idec task_support/driver.c tests/push_decoder_cases.c .task-build/libdecode.a -lm -o .task-build/target
cc -std=c99 -O2 -I. -Icommon -Idec examples/push_decode.c .task-build/libdecode.a -lm -o .task-build/push_decode
bash task_support/baseline.sh
rm -f .task-build/example.yuv
.task-build/push_decode .task-build/fixed.bit .task-build/example.yuv
test -s .task-build/example.yuv
cmp .task-build/example.yuv .task-build/fixed.dec.yuv
cc -std=c99 -O2 -Werror=implicit-function-declaration -I. task_support/api_consumer.c .task-build/libdecode.a -lm -o .task-build/api_consumer
.task-build/api_consumer
