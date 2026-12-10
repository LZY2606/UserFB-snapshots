#!/usr/bin/env bash
# Compare how the same command is reported through a quick shell and through a
# shell whose first few start-ups are slow (as on a freshly booted CI runner).
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
cargo build --release --manifest-path "$root/Cargo.toml" >&2
hf="${CARGO_TARGET_DIR:-$root/target}/release/hyperfine"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# A shell wrapper that burns some CPU on its first three start-ups only.
cat > "$work/coldsh" <<SH
#!/bin/bash
n=\$(cat "$work/count" 2>/dev/null || echo 0)
echo \$((n + 1)) > "$work/count"
if [ "\$n" -lt 3 ]; then
  i=0; while [ \$i -lt 60000 ]; do i=\$((i + 1)); done
fi
exec /bin/sh "\$@"
SH
chmod +x "$work/coldsh"

cmd=${1:-"sleep 0.02"}
for shell in /bin/sh "$work/coldsh"; do
  rm -f "$work/count"
  echo "== --shell=$shell" >&2
  "$hf" --shell="$shell" --runs 20 --metrics time_wall_clock,time_cpu \
    --export-json "$work/out.json" "$cmd"
done
