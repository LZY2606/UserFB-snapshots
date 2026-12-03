# PhosphorJS

This project is archived. @sccolbert has retired from OSS development and no further public updates will be made.

Permission is freely given to hard-fork this project and continue development in the public sphere. However, such a fork **may not use the name(s) PhosphorJS, Phosphor, or the names of the copyright holders without explicit written permission from those copyright holders (which is more than likely @sccolbert), *unless those names already exist in the code at the time the fork was created*.** In short: hard-fork, pick a new name, and move on with life.

---

## Plugin command layering and lifecycle

The application now supports layered command contributions: a direct
`app.commands.addCommand(id, options)` registration is the single
built-in/bottom layer for an id, and plugins add overlapping layers
through scopes. The most recently registered **surviving** contribution
is the current command, so `execute`, `label`, `caption`, `isEnabled`
and every other `CommandRegistry` query/entry point always read the same
layer.

### `app.commandScope(pluginId)`

Returns an `Application.ICommandScope`:

```ts
interface ICommandScope {
  addCommand(id: string, options: CommandRegistry.ICommandOptions): IDisposable;
}
```

- `addCommand` has the same parameters and returns the same
  `IDisposable` as `CommandRegistry.addCommand`. Each call registers one
  layer and the returned disposable removes only that registration;
  disposing it twice is a no-op.
- A scope can only be obtained/used for a plugin that is **activating or
  active**. Unknown ids, registered-but-never-activated plugins and
  unloaded plugins throw.
- The scope is bound to an activation **generation**, not to a global
  "current plugin", so the same scope keeps working across `await`
  points inside `activate()`.
- If activation rejects, the generation is invalidated and every command
  contribution from that attempt is revoked (overlays added by other
  plugins in the meantime survive). A retry starts a fresh generation and
  a fresh scope; old scopes throw on use.
- Direct `app.commands.addCommand(id, ...)` keeps its original duplicate
  error: it throws `Command '<id>' already registered.` whenever the id
  has **any** live contribution, including plugin layers.

### Layer removal and `commandChanged`

For each command id the registry keeps an ordered stack of live layers.

| Event | Emitted as |
| --- | --- |
| First contribution for an id appears | `{ id, type: 'added' }` |
| A new top layer replaces the current one | `{ id, type: 'changed' }` |
| Removing the top layer reveals a surviving lower layer | `{ id, type: 'changed' }` |
| A hidden middle/bottom layer is removed | nothing |
| The last surviving layer disappears | `{ id, type: 'removed' }` |
| A disposable is disposed more than once | nothing |

Visible stack state is committed before the signal is emitted, so
listeners querying the registry observe the consistent new layer.

### `IPlugin.deactivate(app)`

An optional hook, `deactivate?: (app: Application) => void | Promise<void>`,
invoked while unloading. It runs after all command contributions and
scopes of the unloading set have been invalidated, so queries inside the
hook see the restored lower layers and cannot reach commands owned by
other plugins in the same unload set.

### `app.unloadPlugin(id, { cascade })`

```ts
unloadPlugin(id: string, options?: { cascade?: boolean }): Promise<string[]>;
```

- Resolves to the ids actually cleaned up, in **consumer-before-provider**
  cleanup order (lexicographic id tie-break among ready plugins; diamond
  nodes are processed once).
- An unknown id rejects. A registered plugin that was never activated, or
  one already unloaded, resolves to `[]`.
- `cascade: false` (default): if any **active** plugin directly or
  indirectly holds a service provided by the target, the promise rejects
  and commands, services and plugin state are all unchanged.
- `cascade: true`: the transitive closure of active consumers is unloaded
  together with the target.
- Dependency edges are captured from the provider identity actually
  obtained at successful activation. An optional service resolving to
  `null` forms no edge; a provider registered later for the same token
  never rewrites an existing edge.
- Any plugin activation still in flight makes `unloadPlugin` reject
  without changing state; wait for it to settle and retry.
- During an unload, `activatePlugin`, `registerPlugin` and nested
  `unloadPlugin` calls reject/throw; ordinary queries and commands owned
  by plugins outside the cleanup set keep working.
- All command-change notifications for the unload are coalesced to one
  event per affected command id and emitted in lexicographic id order.
- `deactivate` hooks are awaited one at a time in cleanup order; a
  failure does not stop the remaining plugins. The returned promise
  rejects with an `AggregateError` whose `errors` array holds the original
  errors in cleanup order.
- Unloaded plugins remain in `app.listPlugins()` but are no longer active
  services. `app.activatePlugin(id)` or `app.resolveRequiredService(token)`
  activates them again with a fresh generation; scopes from before the
  unload can no longer add commands.

### Running the checks

```sh
node task_support/run.cjs baseline   # original Application/CommandRegistry behavior
node task_support/run.cjs target      # test/plugin-lifecycle.js (four lifecycle groups)
node task_support/build.cjs           # rebuild .task-build/phosphor.js for the browser example
```

The operable browser demo is `examples/plugin-workbench.html`
(see `examples/plugin-workbench.js`).
