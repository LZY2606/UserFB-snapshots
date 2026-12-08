#!/usr/bin/env bash
# usage: peak_rss.sh CMD [ARGS...] < input
# Runs CMD with stdout discarded and prints its exit status and peak resident set size.
# The primary measurement is /usr/bin/time -l's "maximum resident set size" (bytes on
# macOS). Some sandboxes deny the sysctl that /usr/bin/time needs and then omit the RSS
# line; in that case fall back to wait4/getrusage(ru_maxrss), the same high-water mark.
set -u
tmp=$(mktemp "${TMPDIR:-/tmp}/peak_rss.XXXXXX")
rc=0
bytes=""
if [ "$(uname)" = Darwin ]; then
    /usr/bin/time -l "$@" > /dev/null 2> "$tmp"
    rc=$?
    bytes=$(awk '/maximum resident set size/ {print $1}' "$tmp")
    if [ -z "$bytes" ]; then
        # Preserve the caller's stdin (the recording) on fd 3; the python program
        # itself is read from the heredoc on fd 0.
        exec 3<&0
        bytes=$(python3 - "$@" <<'PY'
import resource
import subprocess
import sys

args = sys.argv[1:]
proc = subprocess.run(args, stdin=3, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
# On macOS ru_maxrss is reported in bytes, exactly like /usr/bin/time -l.
print(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss)
sys.exit(proc.returncode)
PY
)
        rc=$?
    fi
else
    /usr/bin/time -v "$@" > /dev/null 2> "$tmp"
    rc=$?
    kb=$(awk -F: '/Maximum resident set size/ {gsub(/ /,"",$2); print $2}' "$tmp")
    bytes=$((kb * 1024))
fi
grep -i "error" "$tmp" | head -n 3
rm -f "$tmp"
echo "exit=$rc peak_rss_bytes=$bytes peak_rss_mib=$(awk -v b="$bytes" 'BEGIN {printf "%.1f", b / 1048576}')"
exit "$rc"
