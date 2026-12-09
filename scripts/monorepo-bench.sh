#!/usr/bin/env bash
# Search a freshly generated monorepo checkout the way the editor plugin does
# (stdout is not a terminal) and report what the run cost.
# usage: scripts/monorepo-bench.sh [query] [extra ag options...]
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
make -s -C "$ROOT" ag
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
TREE="$WORK/mono"
python3 "$ROOT/scripts/gen_monorepo.py" "$TREE" 11 240 200 2
# keep the user's global git excludes out of the picture
export HOME="$WORK/home" XDG_CONFIG_HOME="$WORK/home/.config" GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null
mkdir -p "$HOME"
QUERY="${1:-ctx}"
shift || true
echo "tree: $(find "$TREE" -type f | wc -l | tr -d ' ') files, $(find "$TREE" -type d | wc -l | tr -d ' ') dirs"
cd "$TREE"
/usr/bin/time -l "$ROOT/ag" "$@" "$QUERY" . > "$WORK/out.txt" 2> "$WORK/time.txt" || true
echo "output lines: $(wc -l < "$WORK/out.txt" | tr -d ' ')"
grep -E "real|instructions retired|maximum resident" "$WORK/time.txt"
