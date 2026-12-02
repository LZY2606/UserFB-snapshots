#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/sensitivity.cpp; fi
mkdir -p .task-build
cmake -S . -B .task-build/mx -DCMAKE_BUILD_TYPE=Release -DMATERIALX_BUILD_GEN_OSL=OFF -DMATERIALX_BUILD_GEN_MDL=OFF -DMATERIALX_BUILD_GEN_MSL=OFF -DMATERIALX_BUILD_GEN_SLANG=OFF -DMATERIALX_BUILD_RENDER=OFF -DMATERIALX_INSTALL_RESOURCES=OFF -DMATERIALX_BUILD_USE_CCACHE=OFF -DMATERIALX_BUILD_PYTHON=OFF -DMATERIALX_BUILD_TESTS=OFF
cmake --build .task-build/mx --target MaterialXGenGlsl --clean-first -j 6
c++ -std=c++17 -Isource -I.task-build/mx/source -I. task_support/baseline.cpp .task-build/mx/lib/libMaterialXGenGlsl.a .task-build/mx/lib/libMaterialXGenHw.a .task-build/mx/lib/libMaterialXGenShader.a .task-build/mx/lib/libMaterialXFormat.a .task-build/mx/lib/libMaterialXCore.a -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s source/MaterialXGenGlsl/Sensitivity.h
test -s source/MaterialXGenGlsl/Sensitivity.cpp
c++ -std=c++17 -Isource -I.task-build/mx/source -I. task_support/consumer.cpp .task-build/mx/lib/libMaterialXGenGlsl.a .task-build/mx/lib/libMaterialXGenHw.a .task-build/mx/lib/libMaterialXGenShader.a .task-build/mx/lib/libMaterialXFormat.a .task-build/mx/lib/libMaterialXCore.a -o .task-build/consumer
.task-build/consumer
c++ -std=c++17 -Isource -I.task-build/mx/source -I. -x c++ task_support/driver.c tests/sensitivity.cpp -x none .task-build/mx/lib/libMaterialXGenGlsl.a .task-build/mx/lib/libMaterialXGenHw.a .task-build/mx/lib/libMaterialXGenShader.a .task-build/mx/lib/libMaterialXFormat.a .task-build/mx/lib/libMaterialXCore.a -o .task-build/target
  output_log=$(mktemp 2>/dev/null || echo ".task-build/target_output.$$.log")
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in adjoints compounds compat; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
