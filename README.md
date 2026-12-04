# Extension workbench

This export includes the original Architect production module and the original calculator database plugin. Both use only Node standard modules. The local package metadata removes development commands and dependencies; the production code is unchanged.

Run `node task_support/baseline.cjs`. It resolves plugin metadata through the real synchronous and asynchronous paths, starts a service consumer before its provider in the input configuration, uses the real memory database, loads an additional consuming plugin, and starts a simple group that exports a renamed service. It reports the existing behavior.

`node task_support/run-target.cjs` runs the grouped-services regression in `tests/grouped-services.cjs` (exporting asynchronous `run(check)`). A completion message and a positive assertion count are required.

`node examples/grouped-services.cjs` starts two groups that reuse the same memory-store and consumer modules, writes different records into each independent store, and prints the independent results and the public service names.

# Group nodes

A config node with a `group` field is a composition scope. It may contain plain plugin configs and further groups under `plugins`:

```js
{ group: 'west', imports: { log: 'logger' }, exports: { westCache: 'cache' }, plugins: [ ... ] }
```

- `group` is a unique identifier inside its parent scope, starting with a letter and using only letters, digits, `_` or `-`.
- `imports` maps a name used inside the group to a name visible in the parent scope.
- `exports` maps a name visible to the parent to a name inside the group.
- A group can see services provided by its direct plugins, services exported by its direct child groups, and its explicit `imports`. It cannot read the parent directly, sibling groups, or another group's private services. The root scope keeps the `hub` service; groups reach it only through an explicit import.
- A private service can be re-exported through several levels and under multiple names. Those aliases resolve to the same provider object, whose `setup` runs once.
- Groups may be declared in any order; forward references are resolved.
- Name collisions inside a scope (duplicate providers, export ports, explicit imports) are rejected before any `setup` runs, naming the group path and service.
- Startup order follows the real leaf-service dependency graph, not groups. Only imports/exports forwarding with no provider (port rings), real leaf consumer cycles, and unreachable port targets are rejected before `setup`; errors name the group path and service.
- Each leaf plugin's `options` gets a `scopePath` array (root-to-leaf group names; empty at the root). The original `packagePath` is not rewritten and the config object is not polluted by repeated resolution.
- `resolveConfig` (sync and callback), `createApp`, and `loadAdditionalPlugins` all accept groups. `packagePath` still resolves relative to the supplied base, and package.json `consumes`/`provides` defaults still apply.
- At runtime, `app.services`, `getService`, and `service` events expose only root public names; implementation-qualified names and private services stay hidden. `plugin` events still target the real leaf plugin and carry its `scopePath`. `pluginToPackage` maps public aliases to the real provider and records `scopePath`.
- `loadAdditionalPlugins` accepts groups that can import services the app already exposes, but cannot reach private services of existing groups. A new root group name that duplicates an existing one, or a new public service name that collides, is rejected before setup and the original app keeps working.
- Flat configs continue to work.

