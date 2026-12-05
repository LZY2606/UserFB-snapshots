# JsRender CSP entry — offline precompile + versioned bytecode runtime

JsRender's legacy compiler (`jsrender.js` / `jsrender-node.js`) builds a function
source string and creates it with the `Function` constructor. Pages under a CSP
that disallows `unsafe-eval` cannot use that path.

This directory adds a **second, CSP-safe entry** that reuses JsRender's own
rendering runtime (the `if`/`for`/`include` tags, converters, custom tags,
`View` hierarchy and helper resolution) without any dynamic code generation:

- **Offline precompile** — `csp/precompile.cjs` (CLI) and the
  `precompile*`/`compileBundle` API in `csp/jsrender-csp.js`. Runs at build
  time (Node), parses the supported template subset and emits a **versioned,
  JSON-round-trippable artifact**: a template tree plus stack-machine
  bytecode for expressions.
- **CSP runtime** — `csp/index.cjs` (Node entry, binds to `jsrender-node.js`)
  or `csp/jsrender-csp.js` loaded as a browser `<script>` after
  `jsrender.js` (exposes `window.JsRenderCSP` and auto-attaches
  `window.jsrender.csp`). The runtime validates format version, opcodes and
  operands, then interprets the bytecode. It never calls `eval`, the
  `Function` constructor, `new Function`, or inserts `<script>` nodes.

The legacy `jsrender.templates(markup)` compile path is unchanged and remains
available; the two entries produce identical output and side-effect ordering
for the supported template set (see `task_support/feature.test.cjs`).

## Quick start (Node)

```js
const csp = require('./csp/index.cjs');

// Build time / offline: markup -> versioned JSON artifact
const artifact = csp.precompileBundle({
  streetTmpl: '<i>{{:street}}</i>',
  addressTmpl: "{{:name}} is at {{include address tmpl='streetTmpl'/}}"
});
const json = JSON.stringify(artifact);   // ship this as .json

// Page / runtime side: restore from JSON and render
const restored = JSON.parse(json);
const html = csp.render(restored, {
  name: 'Jim',
  address: { street: 'Main St' }
}, { /* helpers/converters context */ }, { name: 'addressTmpl' });
```

`csp.load(artifact)` returns a bundle with `.templates[name]` (each a normal
JsRender-shaped template object with `.render(data, context)`) and
`.render(name, data, context)`. Loading also registers the named templates in
`jsrender.views.templates`, so `{{include tmpl="name"}}` resolves through the
same registry/view chain as the legacy entry.

## CLI

```sh
# stdin -> one-template artifact
cat main.html | node csp/precompile.cjs --name main > main.json

# markup files as name=path pairs
node csp/precompile.cjs streetTmpl=templates/street.html \
                         addressTmpl=templates/address.html \
                         --out build/artifact.json --pretty

# manifest: { "name": "markup string" } or { "templates": { ... } }
node csp/precompile.cjs --manifest templates.manifest.json -o artifact.json
```

## Browser page

```html
<script src="jsrender.js"></script>
<script src="csp/jsrender-csp.js"></script>
<script>
  // window.jsrender.csp is the bound CSP runtime; window.JsRenderCSP is the
  // compiler/validator/factory core (same API as require('csp/jsrender-csp.js')).
  fetch('artifact.json').then(r => r.json()).then(artifact => {
    document.getElementById('out').innerHTML =
      window.jsrender.csp.render(artifact, data, null, { name: 'main' });
  });
</script>
```

## Supported expression scope

- property paths: `name`, `a.b.c`, `#data`, `#index`, `#parent`, `#root`,
  `#view`, `#getIndex()`, `#parent.type`, literal-string brackets `a["b"]`;
- literals: strings (`'...'`/`"..."` with escapes), numbers, `true`, `false`,
  `null`;
- parentheses; arithmetic `+ - * / %` and unary `! - +`;
- comparison `== != === !== < > <= >=`;
- logical short-circuit `&&`, `||` and `!` (short-circuit values and
  evaluation order match JavaScript);
- ternary `cond ? a : b`;
- registered helper calls `~name(args...)` and methods of registered helper
  objects `~util.method(args...)`; converters via `{{name:expr}}` / `{{>expr}}`.

Template constructs: `{{:expr}}` (raw), `{{>expr}}` (HTML-encoded),
`{{cvt:expr}}` (registered converter), `{{if}}/{{else expr}}/{{else}}/{{/if}}`,
`{{for ...}}...{{/for}}` (including `start/end/step/reverse/sort` props and
`#index`/`#parent`), `{{include ...}}` (block context and `tmpl=` partials),
and registered custom tags (function tags or tag definitions, including
blocks with `{{else}}`).

Outside this scope — arbitrary data-object method calls (e.g.
`name.toUpperCase()`), assignment, `new`, `eval`/dynamic evaluation, dynamic
brackets, code tags `{{* ...}}`, data-link markers `{^{...}}`, unbalanced or
mismatched blocks — the **offline compiler throws a
`JsRenderCspCompileError` carrying `line`, `column` and `offset`** into the
template. The old entry still supports its wider expression grammar.

## Artifact format (version 1)

```json
{
  "f": "jsr-csp",
  "v": 1,
  "t": {
    "templateName": {
      "n": "templateName",
      "b": [
        { "x": "s", "s": "literal text" },
        { "x": "g", "g": "v", "tag": ":", "cv": null, "oe": null, "br": [
          { "a": [ [ ["dpath", ["name"]] ] ], "p": {}, "c": {},
            "pn": { "a": ["name"], "p": {}, "c": {} },
            "body": null, "sc": true }
        ]},
        { "x": "g", "g": "t", "tag": "if", "oe": null, "br": [
          { "a": [ [ ["dpath", ["ok"]] ] ], "p": {}, "c": {},
            "pn": { "a": ["ok"], "p": {}, "c": {} },
            "body": [ /* node tree */ ], "sc": false }
        ]}
      ]
    }
  }
}
```

Expression bytecode is a stack-machine instruction array. Opcodes include
`push`, `data`, `view`, `vget`, `dpath`, `gpath`, `href`, `hcall`,
`hmcall`, `vcall`, arithmetic/comparison/logic operators, `pop`, `jmp`,
`jtrue`, `jfalse`.

## Security model

- `load()` validates `f`/`v`, every node/branch shape, every opcode and its
  operands (identifier allow-lists, blocked `constructor`/`__proto__`
  segments, jump targets inside the instruction stream, argument counts,
  JSON-primitive constants) before any rendering.
- There is **no call-value opcode**. Calls are only:
  - `hcall` / `hmcall` — resolved through `view.ctxPrm(name)`, i.e. the
    render-context helpers and the registered helper store (own-property
    lookup);
  - `vcall` — only the whitelisted `View#getIndex`.
  Property traversal refuses `constructor`/`__proto__`, so a forged artifact
  cannot navigate to the intrinsic `Function` constructor or invoke
  arbitrary object functions by name.
- Tag/converter resolution stays inside JsRender's registries
  (`views.tags`, `views.converters`); an unknown tag/converter is the same
  runtime error as in the legacy entry.
- The runtime is a plain interpreter of data; the only functions it defines
  are loaded with the page/module script itself (which CSP allows).
