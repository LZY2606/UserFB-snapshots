#!/bin/sh
# Runs the notched-beam damage analyses in this directory and summarises
# Newton convergence and the load-point reaction.
#   usage: ./run_beams.sh [path/to/oofem]   (default: ../../build/oofem)
OOFEM=${1:-../../build/oofem}
cd "$(dirname "$0")" || exit 1
for f in notched_*.in; do
    n=${f%.in}
    log=$n.log
    "$OOFEM" -f "$f" > "$log" 2>&1
    rc=$?
    its=$(grep -cE '^NRSolver: [0-9]+ ' "$log")
    nfail=$(grep -c 'Maximum number of iterations reached' "$log")
    reac=$(grep -E 'iDof  2 reaction .*\[bc-id: 3\]' "$n.out" | awk '{print $6}' | tr '\n' ' ')
    echo "$n: exit=$rc newton_iterations=$its steps_out_of_iterations=$nfail"
    echo "  load-point reaction per step: $reac"
done
