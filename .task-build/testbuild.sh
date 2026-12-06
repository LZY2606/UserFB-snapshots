#!/bin/bash
R=/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo
cd "$R"
cmake --build .task-build/mx --target MaterialXGenGlsl -j 6 > .task-build/mx_build2.log 2>&1 || { tail -40 .task-build/mx_build2.log; exit 1; }
echo "LIB_OK"
c++ -std=c++17 -Isource -I.task-build/mx/source -I. -x c++ task_support/driver.c tests/sensitivity.cpp -x none \
  .task-build/mx/lib/libMaterialXGenGlsl.a \
  .task-build/mx/lib/libMaterialXGenHw.a \
  .task-build/mx/lib/libMaterialXGenShader.a \
  .task-build/mx/lib/libMaterialXFormat.a \
  .task-build/mx/lib/libMaterialXCore.a \
  -o .task-build/target 2> .task-build/test_compile.log
COMPILE_RC=$?
if [[ $COMPILE_RC != 0 ]]; then
  echo "TEST_COMPILE_FAILED"
  head -80 .task-build/test_compile.log
  exit 1
fi
echo "TEST_COMPILE_OK"
.task-build/target > .task-build/target.out 2>&1
echo "TARGET_EXIT=$?"
