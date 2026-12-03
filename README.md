This is a source export of the Ace editor. The BSD license is in LICENSE.

No package installation is required. Node.js runs the source modules directly.

Run `node task_support/run.cjs baseline` for the existing command/history checks.
Run `node task_support/serve.cjs` and open the printed local address for the ordinary editor.
The browser loader serves the bundled source locally; it does not fetch a CDN.

`node task_support/run.cjs target` loads task_support/preview.test.cjs.
That file is to be added with the implementation. It should use the exported
`group(name, fn)` and `check(value, message)` functions, with synchronous groups
named isolation, commit and lifecycle. Missing or empty groups are errors.
