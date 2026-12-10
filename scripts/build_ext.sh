#!/usr/bin/env bash
# 不依赖 setuptools：直接用当前 python3 的头文件与 numpy 编出扩展模块（不带 libcurl，只读本地文件）
set -euo pipefail
cd "$(dirname "$0")/.."
PY=${PYTHON:-python3}
INC=$($PY -c 'import sysconfig;print(sysconfig.get_paths()["include"])')
NPINC=$($PY -c 'import numpy;print(numpy.get_include())')
SUF=$($PY -c 'import sysconfig;print(sysconfig.get_config_var("EXT_SUFFIX"))')
${CC:-cc} ${CFLAGS:--O2 -g} -fPIC -shared -undefined dynamic_lookup -DNOCURL -DWITHNUMPY -DNPY_NO_DEPRECATED_API=NPY_1_7_API_VERSION \
  -IlibBigWig -I"$INC" -I"$NPINC" libBigWig/*.c pyBigWig.c -L"$NPINC/../lib" -lnpymath -lz -lm -o "pyBigWig$SUF"
echo "built pyBigWig$SUF"
