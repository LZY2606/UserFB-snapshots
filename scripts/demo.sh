#!/bin/sh
# Feed documents through the tokenizer in different chunkings and compare
# against a single-chunk run; then show peak memory on generated build logs.
set -e
cd "$(dirname "$0")/.."
cargo build --offline --release -q -p tokdump
T=target/release/tokdump

whole=$($T --quiet samples/stream.html)
echo "samples/stream.html whole:     $whole"
for spec in 4096 1 3 rand:7:16; do
  got=$($T --quiet --chunks "$spec" samples/stream.html)
  if [ "$got" = "$whole" ]; then
    echo "  --chunks $spec: same as whole"
  else
    echo "  --chunks $spec: DIFFERENT from whole: $got"
  fi
done

for mib in 4 16 32; do
  echo "--synth buildlog $mib --chunks 4096:"
  $T --quiet --stats --synth buildlog "$mib" --chunks 4096 | sed 's/^/  /'
done
