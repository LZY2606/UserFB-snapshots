#!/usr/bin/env bash
# Parse the sample binlog files in tools/binlogcheck/samples and print a summary.
set -eu
cd "$(dirname "$0")/../.."
go run ./tools/binlogcheck tools/binlogcheck/samples/*.binlog
