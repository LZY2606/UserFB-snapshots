#!/bin/sh
# Builds tools/numbench against include/ and runs it on freshly generated
# sample files. Usage: sh tools/run.sh [count-per-file]
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
n=${1:-1500}
work=$(mktemp -d "${TMPDIR:-/tmp}/numbench.XXXXXX")
trap 'rm -rf "$work"' EXIT
python3 "$here/gen_numbers.py" "$work" 20261209 "$n"
${CXX:-c++} -O2 -std=c++17 -I"$root/include" "$here/numbench.cpp" -o "$work/numbench"
"$work/numbench" "$work/short.txt" "$work/exact.txt" "$work/halfway.txt" "$work/near.txt" "$work/float.txt"
