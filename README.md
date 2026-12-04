# Style workbench

The `lib/` directory is the upstream published CommonJS production code plus the
scoped media-context override view added here. `src/` is its ESM source
counterpart, included for reference. There is no build dependency and no Babel
installation is needed. In the browser, `node task_support/build-demo.cjs`
bundles `lib/` into `examples/editor.js` with `react` mapped to the vendored
`vendor/react` UMD; in Node tests, `task_support/load-ui.cjs` loads
`lib/index.js` with that same local React distribution. `lib/index.js` exports
the `StyleEditor` component as its default and also exposes `parse`,
`stringify`, `prettify`, `analyze` and the `scoped` helper namespace.

## Scoped media-context overrides

Pass a `scope` prop to enable the context panel alongside the original rule
tree:

```js
<StyleEditor
  defaultValue={css}
  outputFormats="preserved"
  scope={{ selector: '.card', mediaPath: [1, 0] }}
  onChange={(text) => console.log(text)}
/>
```

- `selector` is matched verbatim after trimming leading/trailing whitespace;
  there is no DOM matching, selector-list splitting or shorthand expansion.
- `mediaPath` items are the zero-based positions of complete-brace `@media`
  blocks that are direct children of the current container. `[]` is the whole
  stylesheet. Two blocks with identical condition text are still two positions.
  Media expressions are not evaluated, `@import` is not expanded, and
  `@supports`/`@layer`/… are never treated as media ancestors.
- An invalid path renders a locating error and disables all writes; the view
  never falls back to the root.
- The panel collects, for the root and every ancestor level on the path, the
  declarations directly contained in same-selector rules. Sources are ordered
  by their position in the full source; for the same property key
  (`color`/`COLOR` compare equal ASCII-case-insensitively; `--Custom` keeps
  its case), `!important` wins first and the later declaration wins ties. Every
  duplicate/fallback declaration stays visible in the source list.
- Each context+selector owns at most one editor rule, inserted immediately
  before the target media block's closing brace (or at end of file for `[]`) in
  the fixed form `\n.card {\n  color: blue;\n}\n`
  (`color: blue !important;` with the flag). The “局部覆盖” button seeds the
  local value/important flag from the current effective winner; the local
  value and the merged effective value are shown separately, including the
  source that overrides a suppressed local declaration.
- Withdrawing a property removes only that editor declaration; withdrawing the
  last one removes the editor rule and its added newlines, restoring the input
  byte-for-byte when nothing else was edited. Ownership is kept in the
  component across controlled value echoes of its own output; a different
  external source clears the ledger and re-locates.
- The original rule-tree view and direct `Rule`/`Declaration` editing remain
  available via the 规则树 / 上下文覆盖 toggle; the owned rule also appears in
  the tree and is editable there.

## Checks and demo

- `node task_support/baseline.cjs` — the original parser/modifier/serializer
  round-trip checks. (Its final `scope_api=absent` source guard snapshots the
  pre-feature `StyleEditor.js`; the engine assertions before it all pass.)
- `npm test` / `node task_support/run-target.cjs` — runs
  `tests/scoped-overrides.cjs`, which exports an async `run(check)` and asserts
  through the runner's `check`. It covers same-condition media siblings,
  two-level media, the file-end root `!important`, fallback/duplicate
  declarations, custom-property case, byte-exact restore, and real React
  events (jsdom, supplied as a dev dependency) for controlled echo,
  uncontrolled continuous operations and view switching. The runner fails if the
  test file is missing/empty or never calls `check`.
- `node task_support/build-demo.cjs` regenerates `examples/editor.js` from
  `lib/`; open `examples/index.html` offline (React/ReactDOM UMD are vendored
  under `vendor/`) to use the rule tree, the context panel and the preserved
  output textarea, including preset media paths.

`task_support/load-ui.cjs` loads the real CommonJS UI with the local React
distribution; Node tests supply their own DOM (the regression suite uses
`jsdom`).
