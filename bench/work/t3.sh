#!/usr/bin/env bash
set -euo pipefail
/Users/lzy/pro/UserFB/workspace/C01279/attempts/20261209T233003088259Z/repo/bin/word2vec \
  -train /Users/lzy/pro/UserFB/workspace/C01279/attempts/20261209T233003088259Z/repo/bench/work/corpus.txt \
  -output /Users/lzy/pro/UserFB/workspace/C01279/attempts/20261209T233003088259Z/repo/bench/work/ref_cbow_hs.txt \
  -cbow 1 -size 50 -window 5 -negative 0 -hs 1 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0
echo OK
