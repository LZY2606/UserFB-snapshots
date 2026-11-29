#!/bin/bash
set -euo pipefail
mkdir -p .task-build
for name in add code debug decode long_term lpc preprocess rpe gsm_destroy gsm_decode gsm_encode gsm_explode gsm_implode gsm_create gsm_print gsm_option short_term table; do
  cc -std=c99 -O2 -DNeedFunctionPrototypes=1 -DSASR -DWAV49 -Iinc -c "src/$name.c" -o ".task-build/$name.o"
done
ar rcs .task-build/libgsm.a .task-build/add.o .task-build/code.o .task-build/debug.o .task-build/decode.o .task-build/long_term.o .task-build/lpc.o .task-build/preprocess.o .task-build/rpe.o .task-build/gsm_destroy.o .task-build/gsm_decode.o .task-build/gsm_encode.o .task-build/gsm_explode.o .task-build/gsm_implode.o .task-build/gsm_create.o .task-build/gsm_print.o .task-build/gsm_option.o .task-build/short_term.o .task-build/table.o
cc -std=c99 -O2 -DNeedFunctionPrototypes=1 -DSASR -DWAV49 -Iinc task_support/baseline.c .task-build/libgsm.a -o .task-build/baseline
