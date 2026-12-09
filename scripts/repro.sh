#!/bin/sh
# Reproduces the reader problems reported against cpio archives from uploads.
set -u
cd "$(dirname "$0")/.."
tmp=$(mktemp -d "${TMPDIR:-/tmp}/cpio-repro.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

echo "== damaged archives from uploads (both should fail) =="
go run ./cmd/cpiols testdata/bad/no_trailer.cpio testdata/bad/truncated.cpio; echo "exit=$?"

echo "== memory while streaming a crc archive with two 64 MiB files =="
go run ./cmd/mkcpio -n 2 -size 67108864 >"$tmp/big.cpio"
go run ./cmd/cpiols -stats "$tmp/big.cpio" >/dev/null
go run ./cmd/cpiols -skip -stats "$tmp/big.cpio" >/dev/null

echo "== fuzzing the reader for ${FUZZTIME:=30s} =="
go test -run '^$' -fuzz FuzzReader -fuzztime "$FUZZTIME" . 2>&1 | grep -E "panic:|Failing input|^ok|^FAIL"
