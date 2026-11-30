#!/bin/bash
set -euo pipefail
mkdir -p .task-build
build_dir=$(mktemp -d .task-build/build.XXXXXX)
flags=(-std=c++17 -O1 -pthread -Isrc -Ithird_party/glm -Ithird_party/stb/include -Ithird_party/md5 -I. -include cstring -include cfloat)
if [[ $(uname -m) == arm64 || $(uname -m) == aarch64 ]]; then flags+=(-DGLM_FORCE_NEON); else flags+=(-mavx2); fi
sources=(src/Render/Software/RendererSoft.cpp src/Base/Geometry.cpp src/Base/Logger.cpp src/Base/ImageUtils.cpp)
if [[ $1 == target ]]; then
 test -s src/Render/Software/PrtTransferSoft.h
 test -s src/Render/Software/PrtTransferSoft.cpp
 test -s src/Viewer/Shader/Software/PrtSoft.h
 sources+=(src/Render/Software/PrtTransferSoft.cpp)
 flags+=(-include src/Render/Software/PrtTransferSoft.h -include src/Viewer/Shader/Software/PrtSoft.h)
fi
cc -O1 -Ithird_party/md5 -c third_party/md5/md5.c -o "$build_dir/md5.o"
objects=("$build_dir/md5.o")
for source in "${sources[@]}"; do
 object="$build_dir/$(echo "$source" | tr '/.' '__').o"
 c++ "${flags[@]}" -c "$source" -o "$object"
 objects+=("$object")
done
ar rcs "$build_dir/production.a" "${objects[@]}"
cp "$build_dir/production.a" .task-build/production.a
c++ "${flags[@]}" checks/baseline.cpp .task-build/production.a -o .task-build/baseline
