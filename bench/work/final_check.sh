#!/usr/bin/env bash
# Final consolidated verification + headline metrics for the delivered change.
set -uo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
echo "== build (exact makefile flags) =="
make -s -C src word2vec 2>/dev/null
echo "build ok"
echo
echo "== reference binary for comparison =="
[ -x "$W/w2v_orig" ] || cc -O3 -march=native -funroll-loops -Wno-unused-result -o "$W/w2v_orig" "$W/word2vec.orig.c" -lm -pthread 2>/dev/null
[ -f "$W/corpus.txt" ] || python3 bench/gen_corpus.py --out "$W/corpus.txt" --words 400000 --vocab 60000 --seed 5
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
echo
echo "== byte identity (text + binary + save-vocab, all 4 arch combos) =="
bash "$W/difftest.sh" 2>/dev/null | tail -1
echo
echo "== RSS via getrusage wrapper =="
cat > "$W/rsswrap.c" <<'EOF'
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
int main(int argc,char**argv){pid_t p=fork();
 if(p==0){execv(argv[1],argv+1);perror("exec");_exit(127);}
 int st;waitpid(p,&st,0);struct rusage ru;getrusage(RUSAGE_CHILDREN,&ru);
 fprintf(stderr,"peak RSS = %.2f MiB\n",ru.ru_maxrss/1048576.0);
 return WEXITSTATUS(st);}
EOF
cc -O2 -o "$W/rsswrap" "$W/rsswrap.c" 2>/dev/null
echo "-- benchmark corpus (3.3 MB), NEW --"
"$W/rsswrap" bin/word2vec -train "$W/corpus.txt" -output "$W/f.txt" "${ARGS[@]}" >/dev/null
echo "-- benchmark corpus (3.3 MB), ORIGINAL --"
"$W/rsswrap" "$W/w2v_orig" -train "$W/corpus.txt" -output "$W/f.txt" "${ARGS[@]}" >/dev/null
