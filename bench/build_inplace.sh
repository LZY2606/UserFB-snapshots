#!/usr/bin/env bash
# Build the C extension in place without setuptools/pip (offline friendly).
set -euo pipefail
cd "$(dirname "$0")/.."
PY=${PYTHON:-python3}
INC=$("$PY" -c 'import sysconfig; print(sysconfig.get_paths()["include"])')
SUF=$("$PY" -c 'import sysconfig; print(sysconfig.get_config_var("EXT_SUFFIX"))')
case "$(uname -s)" in
  Darwin) LDFLAGS="-bundle -undefined dynamic_lookup" ;;
  *)      LDFLAGS="-shared" ;;
esac
${CC:-cc} -O2 -std=c99 -fsigned-char -Wall -Wsign-compare -Wconversion \
  -fPIC -DNDEBUG=1 -I"$INC" $LDFLAGS \
  immutables/_map.c -o "immutables/_map$SUF"
echo "built immutables/_map$SUF"
