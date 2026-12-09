#!/usr/bin/env bash
# Replays the nightly scoring job on synthetic data whose true posterior is
# known: train with -b 1 at several C values, score a large batch with -b 1,
# and report how far the probabilities are from the truth plus CPU time.
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d "${TMPDIR:-/tmp}/score_replay.XXXXXX")
trap 'rm -rf "$work"' EXIT
make -s svm-train svm-predict 2>"$work/build.log" || { cat "$work/build.log"; exit 1; }
python3 bench/make_data.py "$work/train" --n 3000 --dim 20 --seed 7
python3 bench/make_data.py "$work/batch" --n 20000 --dim 20 --seed 8
cpu() { /usr/bin/time -p "$@" 2>&1 >/dev/null | awk '/^user|^sys/{s+=$2} END{printf "%.2f", s}'; }
for c in 1e-2 1e-4 1e-6; do
  t_train=$(cpu ./svm-train -q -t 0 -b 1 -c "$c" "$work/train" "$work/model")
  t_pred=$(cpu ./svm-predict -b 1 "$work/batch" "$work/model" "$work/out")
  nsv=$(awk '/^total_sv/{print $2}' "$work/model")
  printf 'C=%-5s nSV=%-5s train %ss  score %ss  ' "$c" "$nsv" "$t_train" "$t_pred"
  python3 bench/evaluate.py "$work/out" "$work/batch.truth"
done
