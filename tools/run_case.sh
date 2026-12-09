#!/bin/bash
# Build openLBMflow with the configuration of one example (or any
# configuration file) and run it in a scratch directory, then summarise every
# saved VTK frame.
#   tools/run_case.sh "multiphase static droplet" [workdir]
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CONF="$1"
[ -d "$ROOT/examples/$CONF" ] && CONF="$ROOT/examples/$CONF/openLBMFlow_conf.c"
WORK="${2:-$ROOT/run_case}"
[ -f "$CONF" ] || { echo "usage: $0 <example name | openLBMFlow_conf.c> [workdir]"; exit 2; }
rm -rf "$WORK"; mkdir -p "$WORK"
cp "$ROOT/source/openLBMflow.c" "$WORK/"
cp "$CONF" "$WORK/openLBMFlow_conf.c"
( cd "$WORK" && ${CC:-gcc} ${CFLAGS:--O2} -o openLBMflow openLBMflow.c -lm )
set +e
( cd "$WORK" && /usr/bin/time -p ./openLBMflow ); rc=$?
set -e
echo "exit status: $rc"
python3 "$ROOT/tools/vtistat.py" "$WORK/output"
