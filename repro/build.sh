#!/bin/sh
# Configure and build the headless simulator (no GUI, no Python bindings).
set -e
cd "$(dirname "$0")/.."
OMP_PREFIX=""
for p in /opt/homebrew/opt/libomp /usr/local/opt/libomp; do
  [ -d "$p" ] && OMP_PREFIX="$p" && break
done
EXTRA=""
if [ -n "$OMP_PREFIX" ] && [ "$(uname)" = "Darwin" ]; then
  export CPATH="$OMP_PREFIX/include${CPATH:+:$CPATH}"
  OF="-Xpreprocessor -fopenmp -I$OMP_PREFIX/include"
  set -- -DCMAKE_PREFIX_PATH="$OMP_PREFIX" "-DOpenMP_C_FLAGS=$OF" "-DOpenMP_CXX_FLAGS=$OF" \
    -DOpenMP_C_LIB_NAMES=omp -DOpenMP_CXX_LIB_NAMES=omp -DOpenMP_omp_LIBRARY="$OMP_PREFIX/lib/libomp.dylib"
fi
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DUSE_GUI=OFF -DUSE_PYTHON_BINDINGS=OFF -DUSE_THIRD_PARTY_METHODS=OFF "$@"
cmake --build build -j"${JOBS:-2}" --target SPHSimulator
