#!/usr/bin/env bash
# Build and replay the ingest rule batch against the exprtk.hpp in this checkout.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
out="${TMPDIR:-/tmp}/exprtk_rule_scan.$$"
${CXX:-c++} -std=c++11 -O2 -DNDEBUG -o "$out" "$here/rule_scan.cpp"
"$out" "$@"
rm -f "$out"
