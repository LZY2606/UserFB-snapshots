#!/usr/bin/env bash
# Multi-thread sanity: runs, same vocab order, sane vector magnitudes vs single-thread.
set -euo pipefail
cd "$(dirname "$0")/../.."
W=bench/work
BIN=bin/word2vec
ARGS=(-cbow 0 -size 50 -window 5 -negative 5 -hs 0 -sample 1e-5 -iter 10 -min-count 5 -debug 0)
"$BIN" -train "$W/corpus.txt" -output "$W/mt1.txt" -threads 1 "${ARGS[@]}" >/dev/null 2>&1
for t in 2 4 8; do
  "$BIN" -train "$W/corpus.txt" -output "$W/mt$t.txt" -threads $t "${ARGS[@]}" >/dev/null 2>&1
  # header identical
  if ! cmp -s <(head -1 "$W/mt1.txt") <(head -1 "$W/mt$t.txt"); then echo "threads=$t HEADER DIFF"; exit 1; fi
  # vocab order (first column) identical
  if ! cmp -s <(cut -d' ' -f1 "$W/mt1.txt") <(cut -d' ' -f1 "$W/mt$t.txt"); then echo "threads=$t VOCAB ORDER DIFF"; exit 1; fi
  # magnitude check: mean absolute value within 3x of single-thread
  python3 - "$W/mt1.txt" "$W/mt$t.txt" "$t" <<'PY'
import sys
def stats(p):
    tot=0.0;n=0
    with open(p) as f:
        next(f)
        for line in f:
            for x in line.split()[1:]:
                tot+=abs(float(x));n+=1
    return tot/n
a=stats(sys.argv[1]); b=stats(sys.argv[2]); t=sys.argv[3]
ratio=b/a
print(f"threads={t} meanAbs1={a:.6f} meanAbsT={b:.6f} ratio={ratio:.3f}")
if not (0.33 < ratio < 3.0): print("MAGNITUDE ANOMALY"); sys.exit(1)
PY
done
echo "MULTITHREAD OK"
