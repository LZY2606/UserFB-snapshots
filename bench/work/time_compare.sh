#!/usr/bin/env bash
# Stable user-time comparison (median of 3) using getrusage in-process.
set -uo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
cat > "$W/timewrap.c" <<'EOF'
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
int main(int argc,char**argv){pid_t p=fork();
 if(p==0){execv(argv[1],argv+1);perror("exec");_exit(127);}
 int st;waitpid(p,&st,0);struct rusage ru;getrusage(RUSAGE_CHILDREN,&ru);
 printf("user=%.3fs sys=%.3fs rss=%.2fMiB\n",
  ru.ru_utime.tv_sec+ru.ru_utime.tv_usec/1e6,
  ru.ru_stime.tv_sec+ru.ru_stime.tv_usec/1e6,
  ru.ru_maxrss/1048576.0);
 return WEXITSTATUS(st);}
EOF
cc -O2 -o "$W/timewrap" "$W/timewrap.c" 2>/dev/null
for bin in "$W/w2v_orig" bin/word2vec; do
  echo "== $bin =="
  for i in 1 2 3; do "$W/timewrap" "$bin" -train "$W/corpus.txt" -output "$W/t.txt" "${ARGS[@]}" 2>/dev/null; done
done
