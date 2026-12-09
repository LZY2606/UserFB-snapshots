#!/bin/sh
# Compare whole-buffer parsing against chunked feeding, then stream a large
# document and report peak memory.
set -u
BIN=build/markup-replay
f=examples/window.ui
$BIN "$f" > build/whole.txt
for spec in "--chunk 1" "--chunk 7" "--random 16 --seed 3"; do
  $BIN $spec "$f" > build/split.txt
  if cmp -s build/whole.txt build/split.txt; then
    echo "$spec: identical"
  else
    echo "$spec: DIFFERS from whole-buffer parse"
    diff build/whole.txt build/split.txt | head -6
  fi
done
python3 tools/mkbig.py 300000 > build/big.xml
ls -l build/big.xml | awk '{print "big.xml bytes:", $5}'
# Peak RSS is measured inside the process via getrusage(), which is portable
# and does not rely on /usr/bin/time (unavailable in some sandboxes).
build/mem-rss --chunk 65536 build/big.xml
