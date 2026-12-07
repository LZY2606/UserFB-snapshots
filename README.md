# Extension workbench

This repository contains the original Architect plugin container (`architect.js`, Node standard modules only — no dependencies to install) extended with **composable group nodes** for reusing the same plugin modules and local service names inside isolated scopes.

## Run the checks

```sh
node task_support/run-target.cjs
# → GROUPED_SERVICES_OK assertions=135
npm test        # same command via package.json
node task_support/baseline.cjs
# → BASELINE_OK ... groups_supported=west_scopePath
node examples/grouped-services.cjs
```

`task_support/run-target.cjs` forks a child that loads `tests/grouped-services.cjs`, calls its exported asynchronous `run(check)`, and only reports success when the suite completes with at least one assertion. A missing, empty or early-exiting test fails the runner.

## Group configuration

A config is still an array of leaf plugin configs, but an entry may now be a group node:

```js
{
  group: 'west',                 // unique among siblings; ^[A-Za-z][A-Za-z0-9_-]*$
  imports: { log: 'logger' },    // inner name "log" <- parent layer name "logger"
  exports: { westCache: 'cache' }, // parent-visible "westCache" -> inner name "cache"
  plugins: [ /* leaf configs and/or nested group nodes */ ]
}
```

Rules implemented in `architect.js`:

- A group sees only its direct plugins' provided services, the ports exported by its direct child groups, and its explicit `imports`. Parent, sibling and other groups' private tables are unreachable; `hub` stays root-only and must be imported explicitly inside a group.
- The same package may be installed in two groups under the same local names (`database`, `cache`); each `setup` runs per group and keeps its own state. `imports` keys and `register` `provides` keys remain the plugin author's original local names.
- Every leaf plugin's `options.scopePath` is the array of group names from the root to its group (`[]` for root plugins). The real `packagePath` is never rewritten.
- Export ports are aliases: a private service may cross several group levels and be published under several root names, all pointing at the same object; `setup` runs once per leaf.
- Conflicting bindings, missing port targets, port-only alias rings and real leaf consumption cycles are rejected before any `setup`, with the concrete group path(s) and service name(s). Startup order is a topological sort of the **leaf service graph**, never of whole groups.
- `resolveConfig` (sync and callback forms) recurses through groups and resolves nested `packagePath`s relative to the base passed in; `package.json` `plugin.consumes/provides` defaults still apply.
- At runtime `app.services`, `getService()` and the `service` events expose only root-public names; `plugin` events fire per real leaf and carry `scopePath`; `pluginToPackage[publicAlias]` records the actual provider with `scopePath`, and `packages` lists only public aliases.
- `app.loadAdditionalPlugins` accepts group nodes; new groups may import current root-public services but not old groups' private services. Duplicate root group names or colliding public services are rejected before setup and the running app stays usable. The per-service registration timing and `onDestroy` interface are unchanged; flat configs keep working.

## Files added for this task

- `tests/grouped-services.cjs` — async `run(check)` regression suite driven through real `createApp`, `resolveConfig` (sync + callback) and `loadAdditionalPlugins` calls. It covers two same-package instances with isolation, nested multi-level/multi-alias ports, the left/right group-level pseudo-cycle ordering (`seed` → `grow` → `finish`), a port idle ring, a real leaf cycle, async registration, conflicts, missing ports, hub visibility, additional-plugin rules, flat config and repeated instantiation.
- `tests/fixtures/plugins/mem-store` and `mem-reader` — zero-dependency fixture packages with `package.json` metadata defaults (a fresh in-memory store per setup and a consuming reader).
- `examples/grouped-services.cjs` — starts two isolated memory stores plus their consumers in `west`/`east` groups, writes different records, and prints each side's independent snapshot and the public service names.
