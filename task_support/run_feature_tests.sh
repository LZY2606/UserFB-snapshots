#!/usr/bin/env bash
# Unique regression command for the built-in {{msg}} message-reference feature.
# Runs every TestFeature* regression in the i18n package using the vendored
# dependencies so the command works offline.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

cd "${REPO_ROOT}"
exec go test -mod=vendor ./i18n -run '^TestFeature' -count=1 -v "$@"
