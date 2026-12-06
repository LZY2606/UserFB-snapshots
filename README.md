# Extension workbench

This export includes the Architect production module and the original calculator database plugin. Both use only Node standard modules. The local package metadata removes development commands and dependencies.

Run `node task_support/baseline.cjs`. It resolves plugin metadata through the real synchronous and asynchronous paths, starts a service consumer before its provider in the input configuration, uses the real memory database, loads an additional consuming plugin, and verifies that a malformed group entry is rejected before setup. It only verifies existing behavior.

The grouped-services regression is `tests/grouped-services.cjs`, exporting asynchronous `run(check)`. Run `node task_support/run-target.cjs`; a completion message and a positive assertion count are required. The runnable composition example is `node examples/grouped-services.cjs`.

## Composable group nodes

A config entry may be a group node instead of a plugin:

```js
{
  group: 'west',                                   // unique name at this level
  imports: { log: 'logger' },                      // local name -> parent name
  exports: { westCache: 'cache' },                 // parent-visible name -> local name
  plugins: [ /* leaf plugins and/or nested groups */ ]
}
```

- `group` starts with a letter and contains only letters, digits, `_` or `-`.
- A group sees only its own direct plugins, its direct child groups' exports, and
  its explicit `imports`. It cannot read parent, sibling or other-group private
  services; the root `hub` must be imported explicitly as well.
- Two groups may reuse the same package and the same local service names. Each
  leaf still receives imports and returns `provides` under its original local
  names, and every leaf option object gets a `scopePath` (the root-to-leaf group
  names; `[]` for root plugins). The original `packagePath` is never rewritten.
- A private service may be exported through several levels or under several
  aliases; every alias is the same object and setup runs once.
- Validation (duplicate local names, missing ports, forwarding-only cycles, real
  leaf consumption cycles) happens before any `setup` and reports the concrete
  group path and service name. Startup ordering is computed from real leaf
  dependencies, so cross-boundary pseudo-cycles start correctly.
- At runtime `app.services`, `getService` and `service` events expose only root
  public names; `plugin` events target real leaf plugins and carry `scopePath`,
  and `pluginToPackage`/`packages` never contain private names.
- `loadAdditionalPlugins` accepts group nodes too: new groups may import services
  the running app already exposes, but never old groups' private services.
