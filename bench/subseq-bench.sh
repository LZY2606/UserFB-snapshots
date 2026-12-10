#!/bin/sh
# Extract regions/reads with `seqtk subseq` from synthetic data and report
# instructions retired and peak RSS (macOS /usr/bin/time -l; Linux falls back to -v).
set -e
cd "$(dirname "$0")/.."
make -s seqtk
D=$(mktemp -d "${TMPDIR:-/tmp}/subseq-bench.XXXXXX")
trap 'rm -rf "$D"' EXIT
python3 bench/mkdata.py "$D"
if /usr/bin/time -l true >/dev/null 2>&1; then TF=-l; else TF=-v; fi
for args in "asm.fa asm.bed" "-l 60 asm.fa asm.bed" "ont.fq ont.lst"; do
	( cd "$D" && /usr/bin/time $TF "$OLDPWD/seqtk" subseq $args > out.txt 2> time.txt ) || true
	printf '%-22s out=%s bytes md5=%s\n' "$args" "$(wc -c < "$D/out.txt" | tr -d ' ')" \
		"$( (md5 -q "$D/out.txt" 2>/dev/null || md5sum "$D/out.txt" | cut -d' ' -f1) )"
	grep -E 'instructions retired|maximum resident set size|Maximum resident|Elapsed|real' "$D/time.txt" | sed 's/^ */    /'
done
