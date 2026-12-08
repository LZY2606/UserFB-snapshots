#!/usr/bin/env bash
# Replays the two feeds we see in production through example/jsondump
# with different read sizes and reports CPU time and an output digest.
#
#   bench/replay.sh [ITEMS]
set -eu
cd "$(dirname "$0")/.."
items="${1:-600}"
make -s jsondump
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

python3 bench/gen_inventory.py "$items" 1 > "$work/inventory.json"
python3 - > "$work/readings.ndjson" <<'PY'
import random
rng = random.Random(4)
for _ in range(3000):
    v = rng.choice([rng.randrange(-10**6, 10**6), round(rng.uniform(-1e4, 1e4), 4),
                    "true", "false", "null"])
    print(v if not isinstance(v, str) else v)
PY

digest() { shasum | cut -c1-16; }
run() {
  local input="$1"; shift
  local out

  out=$( { TIMEFORMAT='%U %S'; time ./jsondump "$@" < "$input" > "$work/out"; } 2>&1 )
  printf '  %-18s cpu=%6.2fs digest=%s\n' "$*" "$(echo "$out" | awk '{print $1+$2}')" "$(digest < "$work/out")"
}

echo "inventory.json ($(wc -c < "$work/inventory.json" | tr -d ' ') bytes)"
run "$work/inventory.json" -b 1048576
run "$work/inventory.json" -b 4096
run "$work/inventory.json" -b 64 -s 1

echo "readings.ndjson ($(wc -c < "$work/readings.ndjson" | tr -d ' ') bytes)"
run "$work/readings.ndjson" -b 1048576
run "$work/readings.ndjson" -b 64 -s 1
run "$work/readings.ndjson" -b 7
