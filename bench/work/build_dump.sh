#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
# original dumper
cc -O2 -march=native -c -Dmain=w2v_orig_main "$W/word2vec.orig.c" -o "$W/o_obj.o" -lm -pthread 2>/dev/null
cc -O2 -c "$W/dump_stream.c" -o "$W/dump_orig.o" 2>/dev/null
cc -O2 -o "$W/dump_orig" "$W/o_obj.o" "$W/dump_orig.o" -lm -pthread 2>/dev/null
# new dumper
cc -O2 -march=native -c -Dmain=w2v_new_main src/word2vec.c -o "$W/n_obj.o" -lm -pthread 2>/dev/null
cc -O2 -DNEW -c "$W/dump_stream.c" -o "$W/dump_new.o" 2>/dev/null
cc -O2 -o "$W/dump_new" "$W/n_obj.o" "$W/dump_new.o" -lm -pthread 2>/dev/null
echo built
