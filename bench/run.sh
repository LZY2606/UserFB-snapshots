#!/usr/bin/env bash
# Decompress a sample log-shipper archive (thousands of small gzip members) the way
# the forwarder does: unpigz -p 8 -c, stdout on a UNIX socket.
set -euo pipefail
cd "$(dirname "$0")/.."
make -s CC="${CC:-cc}" pigz >/dev/null
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
python3 bench/gen_archive.py "$work/ship.gz" "${MB:-8}"
echo "archive: $(wc -c < "$work/ship.gz") bytes"
echo "reference (system gzip -dc): $(gzip -dc "$work/ship.gz" | shasum -a 256 | cut -c1-16)"
echo "pigz -p ${P:-8} -dc:"
python3 bench/sockrun.py ./pigz -p "${P:-8}" -dc "$work/ship.gz"
