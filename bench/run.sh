#!/bin/sh
# Build and run the session/object table replay against include/.
set -e
here=$(cd "$(dirname "$0")" && pwd)
out=${TMPDIR:-/tmp}/robin_session_table.$$
${CXX:-c++} -O2 -std=c++17 -I"$here/../include" "$here/session_table.cpp" -o "$out"
"$out" "$@"
rm -f "$out"
