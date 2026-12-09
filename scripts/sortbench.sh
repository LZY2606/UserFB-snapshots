#!/usr/bin/env bash
# Reproduce the slow sort/unique/group_by runs on request-log dumps.
# usage: scripts/sortbench.sh [records] [jq-binary]
set -eu
N="${1:-60000}"
JQ="${2:-./jq}"
[ -x "$JQ" ] || { echo "sortbench: $JQ not found, build jq first" >&2; exit 1; }
WORK="$(mktemp -d "${TMPDIR:-/tmp}/sortbench.XXXXXX")"
trap 'rm -rf "$WORK"' EXIT
python3 - "$N" > "$WORK/log.json" <<'PY'
import json, random, sys
n = int(sys.argv[1]); rnd = random.Random(20261208)
hosts = ["api-%02d.edge.internal" % i for i in range(24)]
paths = ["/v1/orders", "/v1/orders/{id}", "/v1/users/{id}", "/v2/search",
         "/healthz", "/v1/cart", "/v2/items/{id}/stock", "/v1/login"]
recs = []
for i in range(n):
    r = {"ts": 1733712000000 + rnd.randint(0, 86400000),
         "host": rnd.choice(hosts), "path": rnd.choice(paths),
         "status": rnd.choice([200, 200, 200, 201, 204, 304, 400, 404, 429, 500, 503]),
         "bytes": rnd.randint(0, 200000), "lat": round(rnd.lognormvariate(-3, 1), 6),
         "route": {"region": rnd.choice(["us-east-1", "eu-west-1", "ap-south-1"]),
                   "az": rnd.choice("abc"), "pool": rnd.randint(1, 6)}}
    if rnd.random() < 0.3:
        r["retry"] = rnd.randint(1, 3)
    recs.append(r)
for i in range(n // 4):
    recs.append(dict(recs[rnd.randrange(n)]))
rnd.shuffle(recs)
json.dump(recs, sys.stdout, separators=(",", ":"))
PY
echo "records: $(( N + N / 4 ))  file: $(wc -c < "$WORK/log.json") bytes"
run() {
  local label="$1"; shift
  local t
  t=$( { /usr/bin/time -p "$JQ" "$@" "$WORK/log.json" > /dev/null; } 2>&1 | awk '/^user/{u=$2} /^sys/{s=$2} END{printf "%.2f", u+s}')
  printf '%-34s cpu %6s s\n' "$label" "$t"
}
run "length (parse only)"            'length'
run "unique"                          'unique | length'
run "group_by({host,status})"         'group_by({host, status}) | length'
run "sort_by(.route)"                 'sort_by(.route) | length'
run "sort_by(.ts)"                    'sort_by(.ts) | length'
