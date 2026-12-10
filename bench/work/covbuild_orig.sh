#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -threads 1 -debug 0)
cc -O3 -march=native -funroll-loops -fprofile-instr-generate -fcoverage-mapping -g -Wno-unused-result \
   -o "$W/cv_orig" "$W/word2vec.orig.c" -lm -pthread 2>/dev/null
LLVM_PROFILE_FILE="$W/cv_o.profraw" "$W/cv_orig" -train "$W/corpus.txt" -output "$W/cvo.txt" "${ARGS[@]}" >/dev/null 2>&1
xcrun llvm-profdata merge "$W/cv_o.profraw" -o "$W/cv_o.profdata" 2>/dev/null
xcrun llvm-cov export "$W/cv_orig" -instr-profile="$W/cv_o.profdata" > "$W/cov_orig.json" 2>/dev/null
python3 -c 'import json;d=json.load(open("bench/work/cov_orig.json"));print("orig files",len(d["data"][0]["files"]),"segments",sum(len(f["segments"]) for f in d["data"][0]["files"]))'
