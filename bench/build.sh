#!/usr/bin/env bash
# Builds the C extension in place without setuptools (python3 + numpy headers).
set -euo pipefail
cd "$(dirname "$0")/.."
PY="${PYTHON:-python3}"
inc="$("$PY" -c 'import sysconfig; print(sysconfig.get_paths()["include"])')"
npinc="$("$PY" -c 'import numpy; print(numpy.get_include())')"
suffix="$("$PY" -c 'import sysconfig; print(sysconfig.get_config_var("EXT_SUFFIX"))')"
case "$(uname)" in
	Darwin) ldflags="-bundle -undefined dynamic_lookup" ;;
	*) ldflags="-shared -fPIC" ;;
esac
${CC:-cc} -O2 ${CFLAGS:-} $ldflags -I"$inc" -I"$npinc" \
	fast_histogram/_histogram_core.c -o "fast_histogram/_histogram_core$suffix"
