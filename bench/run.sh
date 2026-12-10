#!/bin/sh
# Rebuild annot-tsv and replay the CNV annotation job on synthetic data.
# Prints wall/CPU time and peak memory as reported by /usr/bin/time.
set -e
cd "$(dirname "$0")"
sh ./build.sh
D=$(mktemp -d)
python3 mkdata.py "$D" "${1:-60000}"
TIME="/usr/bin/time -v"
[ "$(uname)" = Darwin ] && TIME="/usr/bin/time -l"
$TIME ../annot-tsv -s "$D/catalog.tsv" -t "$D/calls.tsv" \
    -c chr,beg,end:CHROM,START,END -f gene:GENE -a cnt,nbp -o "$D/annotated.tsv" 2>"$D/time.txt"
grep -E 'real|user|instructions retired|maximum resident|Maximum resident|Elapsed' "$D/time.txt" || cat "$D/time.txt"
wc -l < "$D/annotated.tsv"
rm -rf "$D"
