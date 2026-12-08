#!/usr/bin/env bash
# usage: peak_rss.sh CMD [ARGS...] < input
# Runs CMD with stdout discarded and prints its exit status and peak resident set size.
set -u
tmp=$(mktemp "${TMPDIR:-/tmp}/peak_rss.XXXXXX")
if [ "$(uname)" = Darwin ]; then
    /usr/bin/time -l "$@" > /dev/null 2> "$tmp"
    rc=$?
    bytes=$(awk '/maximum resident set size/ {print $1}' "$tmp")
else
    /usr/bin/time -v "$@" > /dev/null 2> "$tmp"
    rc=$?
    kb=$(awk -F: '/Maximum resident set size/ {gsub(/ /,"",$2); print $2}' "$tmp")
    bytes=$((kb * 1024))
fi
grep -i "error" "$tmp" | head -n 3
rm -f "$tmp"
echo "exit=$rc peak_rss_bytes=$bytes peak_rss_mib=$(awk -v b="$bytes" 'BEGIN {printf "%.1f", b / 1048576}')"
