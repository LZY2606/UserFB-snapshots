#!/usr/bin/env bash
# Decode the sample tiles in tools/tilecheck/samples and print a summary.
set -eu
cd "$(dirname "$0")/../.."
go run ./tools/tilecheck tools/tilecheck/samples/*.mvt
