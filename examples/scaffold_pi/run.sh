#!/bin/bash
# Windowed nucleotide diversity on a simulated draft-assembly cohort.
# usage: bash examples/scaffold_pi/run.sh [workdir]
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
[ -x "$ROOT/bin/vcftools" ] || make -C "$ROOT" -j4 >/dev/null
WORK="${1:-$(mktemp -d "${TMPDIR:-/tmp}/scaffold_pi.XXXXXX")}"
mkdir -p "$WORK"
python3 "$ROOT/examples/scaffold_pi/demo.py" "$ROOT/bin/vcftools" "$WORK"
