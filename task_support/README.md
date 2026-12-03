Use Node.js 22.15 or newer. No installation is needed: JavaScript runtime
dependencies and licenses are included. The import hooks resolve Trix's source
aliases without a bundler; source files under src/trix are executed directly.

Run the supplied production regression with:

    node task_support/baseline.mjs

The starting source also supports a one-time gap witness:

    node task_support/baseline.mjs --starting-point

After implementing file versions, add task_support/attachment-versions.test.mjs
and run:

    node task_support/run-target.mjs

Tests can import Trix, createEditor, window and closeEnvironment from
./environment.mjs. createEditor() returns an initialized, connected trix-editor
element; its editor property is the actual production Editor. Always close the
environment when finished. DOM assertions do not represent visual browser layout
or real operating-system file dialogs. HTTP requests and global fetch are blocked.

Each of at least four node:test cases must call verify from ./checks.mjs, passing
an async or sync function that uses check(condition, message) on production state.
The target file is intentionally absent in the starting source. Missing files,
empty files, no test cases, skipped cases and cases without checked assertions
cause run-target to fail. These structural checks do not determine feature
correctness on their own.

Only runtime JavaScript, package metadata, README files and licenses were copied
from the included dependency archives. Unused TypeScript declarations, maps and
package development sources are omitted. Happy DOM's original HTTPS test
certificate module remains unchanged under testdata/dom-runtime.
