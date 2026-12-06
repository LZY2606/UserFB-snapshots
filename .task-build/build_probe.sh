#!/bin/bash
set -e
R=/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo
c++ -std=c++17 -I$R/source -I$R/.task-build/mx/source -I$R $R/.task-build/probe.cpp \
  $R/.task-build/mx/lib/libMaterialXGenGlsl.a \
  $R/.task-build/mx/lib/libMaterialXGenHw.a \
  $R/.task-build/mx/lib/libMaterialXGenShader.a \
  $R/.task-build/mx/lib/libMaterialXFormat.a \
  $R/.task-build/mx/lib/libMaterialXCore.a \
  -o $R/.task-build/probe
cd $R
.task-build/probe > .task-build/probe.out 2>&1
echo "RUN_EXIT=$?"
