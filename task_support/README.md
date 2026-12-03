The editor-model export retains the original events.js, nodes.js and history.js.
Run `node task_support/run.cjs baseline` for production export/import and history checks.
`load` creates an isolated model with menu, layout and palette services supplied by host.js.
The host has no canvas, jQuery widgets, runtime or credentials. Its validateNode service
only marks a node valid; it does not validate parameter values or implement versioning.
The tests must exercise the actual model, event bus and history implementation.
The optional editor/subflow-versions.js is loaded after the existing modules.

The target file test/subflow-versions.cjs exports a nonempty array of
{group, name, run}. The async-capable run({assert, load}) receives a counted
Node assert/strict facade and the loader. Each case needs actual assertions;
versions, upgrade and history must all contain cases. The runner rejects early
process exit, missing groups, empty exports and assertion failures.
For a browser example, host.js provides createEditorServices(); install its
RED and $ on window before loading editor/events.js, nodes.js and history.js.
This is an editor-model example, not the complete Node-RED application.
