Run `node task_support/baseline.cjs` from the source root. Dependencies are vendored; do not run npm install.

The baseline loads actual production source and JSDOM DOM. It verifies document/buffer and DOM-tree behavior, not native browser layout, pointer hit testing, clipboard or IME.

Future checks run with `node task_support/run-target.cjs`. The target file is intentionally absent until the feature is implemented. Export projection, live_state, lifecycle from test/selection-replay.cjs. Each async-capable function receives the production environment and a `check` object with ok/equal/deepEqual/throws/notEqual, and must execute assertions.

Dependency versions, licenses and tarball integrity are in dependencies.lock.json. Upstream production files are unchanged.
