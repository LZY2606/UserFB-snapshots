#!/usr/bin/env bash
# Build the two C extensions in place without setuptools; afterwards
# `sys.path.insert(0, <repo root>)` (or PYTHONPATH=<repo root>) imports them.
set -euo pipefail
cd "$(dirname "$0")/.."
PY="${PYTHON:-python3}"
PYINC=$("$PY" -c "import sysconfig;print(sysconfig.get_paths()['include'])")
EXT=$("$PY" -c "import sysconfig;print(sysconfig.get_config_var('EXT_SUFFIX'))")
for m in _bitarray _util; do
  ${CC:-cc} -O2 -fPIC -shared -undefined dynamic_lookup -I"$PYINC" \
    "bitarray/$m.c" -o "bitarray/$m$EXT"
done
