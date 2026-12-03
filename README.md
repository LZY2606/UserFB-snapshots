This is a source export of the Ace editor. The BSD license is in LICENSE.

No package installation is required. Node.js runs the source modules directly.

Run `node task_support/run.cjs baseline` for the existing command/history checks.
Run `node task_support/serve.cjs` and open the printed local address for the ordinary editor.
The browser loader serves the bundled source locally; it does not fetch a CDN.

`node task_support/run.cjs target` loads task_support/preview.test.cjs.
That file uses the exported `group(name, fn)` and `check(value, message)` functions,
with synchronous groups named isolation, commit and lifecycle.
Run `node task_support/run.cjs target` to execute the 190 checks covering preview
isolation (two editors/sessions, eligibility, rollback, history/macro exclusion,
multi-range restore), commit (one undo step, macro entry, re-check, failure
rollback, the x/undo/redo narrative) and lifecycle (cancel restore, external
edit/undo/redo/composition/session-switch cancellation, and the
`src/ext/prompt.js` commands panel keyboard/Enter/Esc/IME/session-switch flows).

The browser demo for the reversible command preview is `demo/command_preview.html`:
run `node task_support/serve.cjs` and open
`http://127.0.0.1:8080/demo/command_preview.html`. It uses the same `/bundle.js`
loader, exposes the preview status for two independent editors, and supports
selection, candidate switching, Enter/Esc, undo/redo and composition input.

Preview contract (implemented on `Editor`):

- `beginCommandPreview()` snapshots the session text, all selections with
  directions, scroll position and UndoManager state; returns `false` when a
  preview is already active.
- `previewCommand(name, args)` only runs commands explicitly declared with
  `previewSafe: true`, after the existing `readOnly`/`isAvailable` checks.
  Every call rolls the previous candidate back to the begin snapshot first;
  speculative edits emit real `change` events but are suppressed from the
  UndoManager stacks/clean mark and from macro recording. A `false` result or
  throw rolls the candidate back (errors are rethrown).
- `finishCommandPreview(commit)` restores the snapshot on cancel; on commit it
  restores the base state, re-checks executability and runs the last successful
  candidate once through `CommandManager`, so the transform is one undo step and
  a recording macro gains exactly one entry. Failed/throwing commits restore
  text, history and macro and return `false` (or rethrow).
