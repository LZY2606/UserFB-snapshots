# Extension workbench

This export includes the original Architect production module and the original calculator database plugin. Both use only Node standard modules. The local package metadata removes development commands and dependencies; the production code is unchanged.

## Grouped configs

`architect.js` now supports group nodes in plugin configs, so one application can
run several isolatable sets of extensions that reuse the same plugin modules and
local service names:

```js
const config = [
  {
    group: 'west',
    imports: { log: 'logger' },       // local name -> parent-visible name
    exports: { westCache: 'cache' },  // parent-visible name -> local name
    plugins: [
      { packagePath: 'memory-cache' },            // a normal plugin config
      { group: 'inner', imports: {}, exports: {}, plugins: [...] } // nested group
    ]
  },
  {
    group: 'east',
    imports: {},
    exports: { eastCache: 'cache' },
    plugins: [{ packagePath: 'memory-cache' }]
  }
];
```

Rules:
- `group` must start with a letter and contain only letters, digits, `_` or `-`, and
  must be unique among siblings.
- A group sees only services provided by its direct leaf plugins, export ports of
  its direct child groups, and names in its own `imports`. It never reads parent,
  sibling, or unrelated private tables.
- Only `exports` names are visible to the parent. A private `cache` is not added to
  `app.services`, `getService`, or `service` events.
- Exports may chain through several groups and may alias one provider under several
  names; every alias points to the same object and the provider's `setup` runs once.
- `imports` keys are local names; values are names visible in the parent scope. `exports`
  keys are visible in the parent; values are names visible inside the group.
- A later-declared group or plugin can be referenced by an earlier one.
- `hub` remains available at the root only. Inside a group it must be imported explicitly:
  `imports: { hub: 'hub' }`.
- Conflicts (duplicate providers in a group, an import/export/provider sharing a
  local name), dangling ports, forwarding-only port cycles, and real consumer cycles
  are rejected before any `setup` runs, with the offending group path and service name.

Startup order is computed over the real leaf plugins and their true dependencies,
never treating a group as one node. Async `register` is respected: consumers wait for
their provider to register.

Every leaf plugin receives `options.scopePath`, the array of group names from root
to the leaf (empty for root plugins). `packagePath` is not rewritten; two groups using
the same module get separate resolved copies. `resolveConfig` (sync and callback forms)
and `createApp` both accept groups.

`loadAdditionalPlugins` also accepts groups. New groups can import services the
running app already exposes, but cannot reach old groups' private names. A new root
group name that duplicates an existing one, or a new public service that collides
with an existing one, is rejected before setup and the running app stays usable.

## Running

Run `node task_support/baseline.cjs` for the original flat-config behavior plus a
smoke check that a group export starts its leaf and hides the private name.

Run `node task_support/run-target.cjs` to execute `tests/grouped-services.cjs`,
which exercises two instances of one package, nested aliases, group-border pseudo cycles,
port-only cycles, real consumer cycles, async registration, and `loadAdditionalPlugins`.

Run `node examples/grouped-services.cjs` to boot two independent in-memory stores
and print their separate records and public service names.

