#!/bin/bash
set -e
R=/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo
cd "$R"
cmake -S . -B .task-build/mx -DCMAKE_BUILD_TYPE=Release -DMATERIALX_BUILD_GEN_OSL=OFF -DMATERIALX_BUILD_GEN_MDL=OFF -DMATERIALX_BUILD_GEN_MSL=OFF -DMATERIALX_BUILD_GEN_SLANG=OFF -DMATERIALX_BUILD_RENDER=OFF -DMATERIALX_INSTALL_RESOURCES=OFF -DMATERIALX_BUILD_USE_CCACHE=OFF -DMATERIALX_BUILD_PYTHON=OFF -DMATERIALX_BUILD_TESTS=OFF > .task-build/cmake_reconf.log 2>&1
echo "CONFIGURE_OK"
cmake --build .task-build/mx --target MaterialXGenGlsl -j 6 > .task-build/mx_build.log 2>&1
echo "BUILD_OK"
c++ -std=c++17 -Isource -I.task-build/mx/source -I. task_support/consumer.cpp \
  .task-build/mx/lib/libMaterialXGenGlsl.a .task-build/mx/lib/libMaterialXGenHw.a \
  .task-build/mx/lib/libMaterialXGenShader.a .task-build/mx/lib/libMaterialXFormat.a \
  .task-build/mx/lib/libMaterialXCore.a -o .task-build/consumer
echo "CONSUMER_BUILD_OK"
.task-build/consumer
echo "CONSUMER_RUN_EXIT=$?"
