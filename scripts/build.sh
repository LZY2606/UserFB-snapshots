#!/bin/sh
# Build the lha command line tool without autotools.
#
#   sh scripts/build.sh [output binary] [extra compiler flags...]
#
# Default output is build/lha.  Source lists are taken from lib/Makefile.am
# (SRC) and src/Makefile.am (SOURCE_FILES), so new files added there are
# picked up automatically.  Example sanitizer build:
#
#   sh scripts/build.sh build/lha-asan -O1 -g -fsanitize=address,undefined
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
out=${1:-$root/build/lha}
[ $# -gt 0 ] && shift
mkdir -p "$(dirname "$out")"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/lhasa-build.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cat > "$tmp/config.h" <<CFG
#define PACKAGE_NAME "Lhasa"
#define PACKAGE_TARNAME "lhasa"
#define PACKAGE_VERSION "0.5.0"
#define PACKAGE_STRING "Lhasa 0.5.0"
CFG
srcs() {  # <Makefile.am> <variable> <dir>
	awk -v var="$2" '
		$0 ~ "^"var"[ \t]*=" { on = 1; sub("^"var"[ \t]*=", "") }
		on { line = $0; cont = (line ~ /\\[ \t]*$/); gsub(/\\/, "", line);
		     n = split(line, w, /[ \t]+/);
		     for (i = 1; i <= n; i++) if (w[i] ~ /\.c$/) print w[i];
		     if (!cont) on = 0 }' "$1" | sed "s|^|$3/|"
}
files="$(srcs "$root/lib/Makefile.am" SRC "$root/lib") $(srcs "$root/src/Makefile.am" SOURCE_FILES "$root/src")"
${CC:-cc} -O2 -Wall "$@" -I"$tmp" -I"$root" -I"$root/lib" -I"$root/lib/public" $files -o "$out"
