#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
"$W/w2v_orig" -train "$W/corpus.txt" -output "$W/h1o.txt" -cbow 0 -negative 0 -hs 1 -size 50 -window 5 -sample 1e-5 -iter 1 -min-count 5 -threads 1 -debug 0 >/dev/null 2>&1
bin/word2vec        -train "$W/corpus.txt" -output "$W/h1n.txt" -cbow 0 -negative 0 -hs 1 -size 50 -window 5 -sample 1e-5 -iter 1 -min-count 5 -threads 1 -debug 0 >/dev/null 2>&1
echo "--- first differing line numbers ---"
diff <(cut -d' ' -f1 "$W/h1o.txt" | head -1) <(cut -d' ' -f1 "$W/h1n.txt" | head -1) >/dev/null && echo "header same"
awk '{for(i=2;i<=NF;i++){if(NR==1)next; if(!(($i+0)>=-1e9)){print "nan line",NR; exit}}}' "$W/h1n.txt"
# compare line by line, report first line that differs
paste "$W/h1o.txt" "$W/h1n.txt" | awk -F'\t' '{if($1!=$2){print "first diff at output line", NR; print "O:",substr($1,1,90); print "N:",substr($2,1,90); exit}}'
