# JsRender CSP bytecode entry

A CSP-friendly compilation path for JsRender. Pages under a CSP that forbids
`unsafe-eval` cannot run JsRender's legacy runtime codegen (`new Function(...)`).
This module adds:

1. **Offline precompile entry** — compiles a restricted template/expression
   grammar into a versioned, JSON-round-trippable bytecode artifact. The
   compiler itself uses no `eval`/`Function`.
2. **Separate CSP runtime entry** — loads and validates the artifact and
   executes it with a small stack interpreter. It never calls `eval`, the
   `Function` constructor, or inserts `<script>` nodes. Tag / `if` / `for` /
   `include` / converter / custom-tag semantics are executed by JsRender's own
   View and tag runtime (`jsr.views.sub._tag`, `_cnvt`, `View`,
   `renderContent`), so this is a new frontend for the same engine — not a
   second template engine.

The legacy `$.templates(markup)` compile path is unchanged and remains fully
available.

## Files

| File | Role |
| --- | --- |
| `csp/jsrender-csp.js` | Isomorphic core + entry. CommonJS in Node (wires `../jsrender-node.js`); plain `<script>` in the browser publishes `window.JsRenderCsp` against `window.jsrender` from `jsrender.js`. The exact same file is used in both environments and exports the same API. |
| `csp/index.js` | Node `require('./csp')` entry (re-exports `jsrender-csp.js`). |
| `csp/precompile-cli.cjs` | Offline CLI: manifest JSON or single markup file → artifact JSON. |
| `task_support/feature.test.cjs` | Centralized regression (run `node task_support/feature.test.cjs`). |
| `task_support/fixtures.cjs` | Shared template group / resource registration used by Node and browser-VM tests. |
| `task_support/csp_lock_probe.cjs` | Fresh-process probe that locks `Function`/`eval` before loading the CSP entry. |

## Offline precompilation (build time)

Node:

```js
const csp = require('./csp');                 // -> csp/jsrender-csp.js
const artifact = csp.precompileBundle({
  main: '<h1>{{:title}}</h1>{{for items}}<li>{{:#index}} {{>name}}</li>{{/for}}',
  part: '<i>{{>name}}</i>'
}, { entry: 'main' });

fs.writeFileSync('csp-artifact.json', JSON.stringify(artifact)); // JSON data only
```

Single template:

```js
const artifact = csp.precompile('Hello {{>name}}', { name: 'main' });
```

CLI:

```sh
node csp/precompile-cli.cjs manifest.json -o csp-artifact.json
node csp/precompile-cli.cjs --file template.html --name main -o artifact.json
```

`manifest.json`:

```json
{
  "entry": "main",
  "templates": {
    "main": "{{include tmpl=\"part\"/}}",
    "part": "@./partials/part.html"
  }
}
```

## Page runtime (CSP-safe)

Browser page (no `unsafe-eval` needed):

```html
<script src="jsrender.js"></script>
<script src="csp/jsrender-csp.js"></script>
<script>
  // artifact is a JSON document fetched/inlined as data
  const artifact = JSON.parse(document.getElementById('csp-artifact').textContent);
  const rt = window.JsRenderCsp.loadArtifact(artifact);

  // Register helpers/converters/tags exactly as with the legacy entry:
  window.jsrender.views.helpers({ upper: (s) => s.toUpperCase() });
  window.jsrender.views.tags({ myTag: function (v) { return '[' + v + ']'; } });

  const html = rt.render('main', data, { /* render context/helpers */ });
</script>
```

Node page/service:

```js
const csp = require('./csp');
const rt = csp.loadArtifact(JSON.parse(fs.readFileSync('csp-artifact.json', 'utf8')));
const html = rt.render('main', data, helpersOrContext);
```

Named templates inside the artifact bundle resolve through the runtime's
private template map (so `{{include tmpl="part"}}` works offline); names also
resolve through the normal JsRender registries (`$.views.templates`,
template-private resources). Register helpers/converters/tags with the usual
`jsr.views.helpers(...)` / `converters(...)` / `tags(...)` APIs — the bytecode
only references them by name and every call is dispatched through that
registry.

## Supported expression grammar

- property paths: `a.b.c`, `a["k"]`, `a[0]`, dynamic brackets `a[k]`;
- view paths: `#index`, `#parent`, `#data`, `#name` (same lowering as legacy);
- helper references/calls: `~title`, `~fmt(x, 1)`, `~util.fmt(x)`;
- literals: strings (`'...'`, `"..."`), numbers, `true`, `false`, `null`;
- parentheses; arithmetic `+ - * / %`; comparisons `=== !== == != < > <= >=`;
- logical short-circuit `&&` / `||`; unary `! - +`; ternary `cond ? a : b`.

Template features: plain output `{{:e}}`, escaped output `{{>e}}`, converters
`{{cv:e}}`, `{{if}}/{{else cond}}/{{else}}`, `{{for}}` (with `#index` and
`{{else}}`), `{{include ...}}` (named `tmpl=...`, block context form, nested
composition), and registered custom tags (function tags and tag definitions
with `render`/`flow`).

Not supported — rejected **at offline compile time with a template
line/column error**: arbitrary object-method calls on data/view paths
(`a.foo()`), assignment (`a = b`), constructors (`new X()`), dynamic
`eval`/`Function` calls, optional chaining and other JS syntax outside the
grammar, `{{* ...}}` code tags, and `constructor`/`__proto__`/`prototype`
path segments.

## Artifact contract and validation

```json
{
  "format": "jsrender-csp-bytecode",
  "version": 1,
  "compiler": "jsrender-csp-precompile",
  "entry": "p0",
  "programs": [
    { "id": "p0", "publicName": "main", "markup": "...", "uv": false,
      "childIds": ["p1"], "code": [ /* statement opcodes */ ] }
  ]
}
```

`loadArtifact` verifies the format/version, the opcode set, operand types and
ranges, jump targets, program/child references, descriptor shapes and
JSON-only operands. Call opcodes are registry-bound (`callHelper`,
`callHelperMethod`); there is **no generic call opcode**, so a forged
instruction stream cannot invoke arbitrary functions reached from data
objects. Unknown opcodes or malformed operands throw `JsRender CSP Artifact
Error` before any rendering.

## Parity and CSP proof

`task_support/feature.test.cjs` compares the legacy entry and the CSP entry
on one shared template group (output, helper/converter/tag side-effect order,
`useViews` view-path selection and error attribution), covering nested
`for`/`include`, custom tags and short-circuiting. It also:

- runs the Node CSP entry in a child process after replacing `global.Function`
  and `global.eval` with immediately-throwing functions, executing a
  JSON-restored artifact;
- loads `jsrender.js` + this file in a `vm` browser sandbox (including a
  `Function`/`eval`-locked realm) and runs the same matrix;
- statically scans this source for `new Function` / `eval(` / script
  insertion.

```sh
node task_support/feature.test.cjs      # or: node --test task_support/feature.test.cjs
```
