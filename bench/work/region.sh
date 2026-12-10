#!/usr/bin/env bash
# Emit region/line execution counts with correct source path mapping.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
echo "=== NEW key region counts (TrainModelThread) ==="
xcrun llvm-cov export "$W/c_new" -instr-profile="$W/lc_n.profdata" -path-equivalence="$PWD","$PWD" src/word2vec.c 2>/dev/null \
  | python3 -c 'import json,sys; d=json.load(sys.stdin);
for f in d["data"][0]["files"]:
  for seg in f.get("segments",[]):
    ln,col,cnt,isreg,hasCount,isGap=seg[0],seg[1],seg[2],seg[3],seg[4],seg[5]
    if hasCount and cnt>500000: print(ln,col,cnt)' 2>/dev/null | head -40 || echo "export failed"
