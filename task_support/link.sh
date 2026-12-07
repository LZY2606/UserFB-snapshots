#!/bin/bash
set -euo pipefail
flags=(-std=c++17 -O1 -pthread -Isrc -Ithird_party/glm -Ithird_party/stb/include -Ithird_party/md5 -I. -include cstring -include cfloat -include src/Render/Software/PrtTransferSoft.h -include src/Viewer/Shader/Software/PrtSoft.h)
if [[ $(uname -m) == arm64 || $(uname -m) == aarch64 ]]; then flags+=(-DGLM_FORCE_NEON); else flags+=(-mavx2); fi
if [[ $(uname -s) == Darwin ]]; then whole=(-Wl,-force_load,.task-build/production.a); else whole=(-Wl,--whole-archive .task-build/production.a -Wl,--no-whole-archive); fi
echo API_CONSUMER_BEGIN
c++ "${flags[@]}" task_support/api_consumer.cpp "${whole[@]}" -o .task-build/api_consumer
.task-build/api_consumer
echo API_CONSUMER_PASS
test -s examples/prt_edit.cpp
c++ "${flags[@]}" examples/prt_edit.cpp "${whole[@]}" -o .task-build/example
mkdir -p .task-build
example_dir=$(mktemp -d .task-build/example.XXXXXX)
.task-build/example "$example_dir"
c++ -std=c++17 -O1 task_support/check_ppm.cpp -o .task-build/check_ppm
.task-build/check_ppm "$example_dir/before.ppm" "$example_dir/after.ppm"
c++ -std=c++17 -O1 task_support/check_work.cpp -o .task-build/check_work
.task-build/check_work "$example_dir/work.csv"
c++ "${flags[@]}" task_support/driver.c checks/prt_target.cpp "${whole[@]}" -o .task-build/target
