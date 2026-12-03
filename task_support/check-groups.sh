#!/bin/sh
set -eu
for name in Admission Handlers Replies Deadline; do
 count=$(grep -c "SHUTDOWN_CHECK TestShutdown$name" "$1" || :)
 test "$count" -ge 3 || { echo "missing assertions: TestShutdown$name" >&2; exit 1; }
done
