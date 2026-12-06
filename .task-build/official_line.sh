#!/bin/bash
R=/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo
cd "$R"
c++ -std=c++17 -Isource -I.task-build/mx/source -I. -x c++ task_support/driver.c tests/sensitivity.cpp .task-build/mx/lib/libMaterialXGenGlsl.a .task-build/mx/lib/libMaterialXGenHw.a .task-build/mx/lib/libMaterialXGenShader.a .task-build/mx/lib/libMaterialXFormat.a .task-build/mx/lib/libMaterialXCore.a -o .task-build/target_official_line 2> .task-build/official_compile.log
echo "OFFICIAL_LINE_RC=$?"
grep -cE 'error:' .task-build/official_compile.log || true
head -5 .task-build/official_compile.log | cut -c1-200
ls -la .task-build/target_official_line 2>/dev/null || true
