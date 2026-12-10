#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
cc -O2 -march=native -c -Dmain=w2v_om "$W/word2vec.orig.c" -o "$W/to1.o" -lm -pthread 2>/dev/null
cc -O2 -march=native -c -Dmain=w2v_nm src/word2vec.c        -o "$W/tn1.o" -lm -pthread 2>/dev/null
cc -O2 -c "$W/dump_tree.c" -o "$W/dt.o" 2>/dev/null
cc -O2 -o "$W/dt_orig" "$W/to1.o" "$W/dt.o" -lm -pthread 2>/dev/null
cc -O2 -o "$W/dt_new"  "$W/tn1.o" "$W/dt.o" -lm -pthread 2>/dev/null
"$W/dt_orig" "$W/corpus.txt" > "$W/tree_orig.txt" 2>/dev/null
"$W/dt_new"  "$W/corpus.txt" > "$W/tree_new.txt" 2>/dev/null
wc -l "$W/tree_orig.txt" "$W/tree_new.txt"
cmp "$W/tree_orig.txt" "$W/tree_new.txt" && echo "TREE IDENTICAL" || { echo "TREE DIFFERS"; diff "$W/tree_orig.txt" "$W/tree_new.txt" | head -10; }
