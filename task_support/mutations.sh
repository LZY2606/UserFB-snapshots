#!/bin/bash
# Build three independent, mutually isolated mutant encoder copies and prove
# that each one compiles, runs a real encode and is rejected at runtime by the
# standalone HRD auditor.  The pristine working tree and the normal library are
# never modified: every mutant gets its own fresh source copy under
# .task-build/mutants/kindN, mutated by fixed source anchors exactly once.
set -euo pipefail
cd "$(dirname "$0")/.."

cc -std=c11 -O1 task_support/mutate.c -o .task-build/mutate
rm -rf .task-build/mutants
mkdir -p .task-build/mutants

source_items="AUTHORS COPYING Makefile autocomplete.c common config.guess config.sub configure doc encoder example.c extras filters input output tools version.sh x264.c x264.h x264cli.h x264dll.c x264res.manifest x264res.rc"

for kind in 1 2 3; do
  dst=".task-build/mutants/kind${kind}"
  mkdir -p "$dst/source" "$dst/build"
  for item in $source_items; do
    if [[ -e $item ]]; then cp -R "$item" "$dst/source/"; fi
  done
  if [[ $kind == 3 ]]; then part=encoder/encoder.c; else part=encoder/ratecontrol.c; fi
  # Fixed-anchor, exactly-once replacement; mutate.c errors out otherwise.
  .task-build/mutate "$kind" "$part" "$dst/source/$part.new"
  mv "$dst/source/$part.new" "$dst/source/$part"
  (
    cd "$dst/build"
    bash ../source/configure --disable-cli --disable-asm --disable-opencl \
      --enable-static --bit-depth=8 --chroma-format=420 \
      --disable-avs --disable-swscale --disable-lavf --disable-ffms \
      --disable-gpac --disable-lsmash --extra-cflags=-std=gnu11
    make -j2 libx264.a
  ) >"$dst/build.log" 2>&1
  cc -std=c99 -O1 -I"$dst/source" -I"$dst/build" \
    task_support/baseline.c "$dst/build/libx264.a" -lm -lpthread \
    -o "$dst/producer"
  "$dst/producer" "$dst/output" observe >"$dst/encode.log" 2>&1
  test -s "$dst/output.264"
  test -s "$dst/output.tsv"
  set +e
  .task-build/hrd_audit "$dst/output.264" "$dst/output.tsv" >"$dst/audit.log" 2>&1
  status=$?
  set -e
  [[ $status == 1 ]]
  grep -Eq '^HRD_MISMATCH au=[0-9]+ reason=.+' "$dst/audit.log"
  printf 'MUTANT_REJECTED kind=%s build=0 encode=0 audit=1 log=%s\n' \
    "$kind" "$dst/audit.log"
done
