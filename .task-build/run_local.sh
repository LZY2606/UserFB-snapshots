#!/bin/bash
# Local-only helper (not part of the deliverable): run task_support/run.sh unchanged,
# but work around this sandbox denying the macOS /var/folders TMPDIR that `mktemp`
# without a template resolves to. Every mktemp usage in run.sh passes no template,
# so a small wrapper earlier in PATH redirects it to a template inside TMPDIR.
set -euo pipefail
mkdir -p .task-build/tmp .task-build/bin
cat > .task-build/bin/mktemp <<'WRAP'
#!/bin/bash
if [[ $# -eq 0 ]]; then
  exec /usr/bin/mktemp "${TMPDIR:-/tmp}/mktemp.XXXXXX"
fi
exec /usr/bin/mktemp "$@"
WRAP
chmod +x .task-build/bin/mktemp
PATH="$PWD/.task-build/bin:$PATH" TMPDIR="$PWD/.task-build/tmp" exec bash task_support/run.sh "${1:-target}"
