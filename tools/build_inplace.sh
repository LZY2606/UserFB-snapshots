#!/usr/bin/env bash
# 不依赖 setuptools 的就地构建：把 numexpr.interpreter 扩展编进源码树，之后 `sys.path.insert(0, <仓库根>)` 即可 import。
set -euo pipefail
cd "$(dirname "$0")/.."
PY="${PYTHON:-python3}"
PYINC=$("$PY" -c "import sysconfig;print(sysconfig.get_paths()['include'])")
NPINC=$("$PY" -c "import numpy;print(numpy.get_include())")
EXT=$("$PY" -c "import sysconfig;print(sysconfig.get_config_var('EXT_SUFFIX'))")
V=$(cat VERSION)
printf "__version__ = '%s'\nversion = '%s'\nnumpy_build_version = '%s'\nplatform_machine = '%s'\n" \
  "$V" "$V" "$("$PY" -c 'import numpy;print(numpy.__version__)')" "$(uname -m)" > numexpr/version.py
${CXX:-clang++} -O3 -std=c++11 -fPIC -shared -undefined dynamic_lookup \
  -DNPY_TARGET_VERSION=NPY_1_23_API_VERSION -I"$PYINC" -I"$NPINC" \
  numexpr/interpreter.cpp numexpr/module.cpp numexpr/numexpr_object.cpp -o "numexpr/interpreter$EXT"
