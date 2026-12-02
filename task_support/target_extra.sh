#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
c++ -std=c++11 -Iinclude task_support/api_consumer.cc .task-build/cmake/src/lib/libexhale.a -pthread -o .task-build/api_consumer
.task-build/api_consumer
test -s examples/grouping_preview.cc
c++ -std=c++11 -Iinclude -I. examples/grouping_preview.cc .task-build/cmake/src/lib/libexhale.a -pthread -o .task-build/grouping_preview
rm -f .task-build/grouping-preview.asc .task-build/grouping-preview.au .task-build/grouping_example.log
.task-build/grouping_preview .task-build > .task-build/grouping_example.log
cat .task-build/grouping_example.log
awk '/^GROUPING_PREVIEW aus=[0-9]+ short_frames=[0-9]+ novel_masks=[0-9]+ PASS$/ {split($2,a,"=");split($3,s,"=");split($4,m,"=");if(a[2]>=20&&s[2]>=1&&m[2]>=1)ok=1}END{exit !ok}' .task-build/grouping_example.log
test -s .task-build/grouping-preview.asc
test -s .task-build/grouping-preview.au
