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
if [ "$(uname)" = Darwin ]; then
  /usr/bin/time -l $BIN --quiet --chunk 65536 build/big.xml 2> build/time.txt
  grep "maximum resident" build/time.txt
else
  /usr/bin/time -v $BIN --quiet --chunk 65536 build/big.xml 2> build/time.txt
  grep "Maximum resident" build/time.txt
fi
